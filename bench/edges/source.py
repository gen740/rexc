"""Exercise the public byte APIs on two pinned C++ corpora."""

import csv
import hashlib
import io
import re
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

sys.path.insert(0, "bench/rebar")
import blocked
from full import ENGINES

REV = "a3788471dbb867d99ae11afba592f7c8b82611f5"
CORPORA = {
    "source": (["include/rexc"], ".hh",
               "382d6fa880e00afc73aa0c78c86d3e1237c82a56ac636593539febf4621ee47a"),
    "programs": (["tests", "bench"], ".cc",
                 "a755684eaa44c68252683f4b7079ee8596414c4007f5ae636979bcd70028eef0"),
}
CASES = [
    ("includes", "grep-captures", rb'^#include [<"]([^>"]+)[>"]'),
    ("conditionals", "grep", rb'^#[ \t]*(?:if|ifdef|elif)\b'),
    ("macro-names", "count", rb'\bREXC_[A-Z_0-9]+\b'),
    ("quiet-macros", "count", rb'\bREXC_[A-Z_0-9]+_SVE\b'),
    ("comments", "count-spans", rb'//[^\n]*'),
    ("annotations", "grep", rb'//.*(?:TODO|FIXME|XXX|HACK)'),
    ("identifier", "count", rb'[A-Za-z_][a-zA-Z_0-9]*'),
    ("qualified-names", "count-spans", rb'[A-Za-z_]\w*(?:::\w+)+'),
    ("members", "count-captures", rb'(\w+)(?:\.|->)(\w+)\('),
    ("template-headers", "grep-captures", rb'^[ \t]*template\s*<([^>]+)>'),
    ("type-names", "count-captures", rb'\b(class|struct|enum|using)\s+([a-zA-Z_]\w*)'),
    ("keywords", "count", rb'\b(?:for|while|do|continue|else|case|break|switch|if|return)\b'),
    ("spaced-keywords", "grep-captures", rb'([ \t]*)\b(?:if|for|while|switch|return)\b([ \t]*)'),
    ("integer-width", "count-spans", rb'\b(?:u?int(?:8|16|32|64)_t|size_t)\b'),
    ("hexadecimal", "count", rb'0[xX][a-fA-F0-9]+[uUlL]*'),
    ("numeric-literals", "count", rb'\b[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?\b'),
    ("quoted", "count-spans", rb'"(?:[^"\\\n]|\\.)*"'),
    ("trailing-space", "grep", rb'[ \t]+$'),
    ("blank", "grep", rb'^[ \t]*$'),
    ("long-line", "grep", rb'^.{100}'),
    ("repeated-spaces", "count", rb' {4,}'),
    ("branch-operators", "count", rb'&&|\|\||==|!=|>=|<='),
    ("bracket-index", "count-captures", rb'\b(\w+)\[([^\]\n]{1,24})\]'),
    ("early-returns", "grep-captures", rb'^\s*if\s*\((.*)\)\s+return\s+([^;]+);'),
    ("word-suffix", "count", rb'\b[a-zA-Z_]\w*_t\b'),
    ("constant-expressions", "grep", rb'\b(?:consteval|constexpr)\b.*\('),
    ("path-components", "count-captures", rb'(\w+)/(\w+)\.hh'),
    ("task-markers", "grep", rb'(?i)\b(?:todo|fixme|xxx|note)\b'),
]


def snapshot(corpus):
    paths, extension, digest = CORPORA[corpus]
    data = subprocess.check_output(["git", "archive", REV, *paths])
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        files = sorted(f.name for f in archive if f.isfile() and f.name.endswith(extension)
                       and not f.name.endswith("unicode_data.hh"))
        text = b"\n".join(archive.extractfile(name).read() for name in files)
    if hashlib.sha256(text).hexdigest() != digest:
        raise RuntimeError("C++ corpus differs from the recorded revision")
    return text


def expected(pattern, model, text):
    # Python's bytes mode independently checks ASCII classes and boundaries.
    regex = re.compile(pattern)
    if model == "grep":
        return sum(regex.search(line) is not None for line in text.split(b"\n")[:-1])
    if model == "count":
        return sum(1 for _ in regex.finditer(text))
    if model == "count-spans":
        return sum(m.end() - m.start() for m in regex.finditer(text))
    if model not in ("grep-captures", "count-captures"):
        raise ValueError(model)
    records = text.split(b"\n")[:-1] if model == "grep-captures" else [text]
    return sum(1 + sum(g is not None for g in m.groups())
               for record in records for m in regex.finditer(record))


def main(binary, root, corpus):
    inputs = root / "inputs"
    inputs.mkdir(exist_ok=True, parents=True)
    shutil.copy2(binary, root / "compare")
    text = snapshot(corpus)
    (inputs / "source").write_bytes(text)
    cases = {}
    for name, model, pattern in CASES:
        count = str(expected(pattern, model, text))
        (inputs / name).write_bytes(pattern)
        cases[name] = dict(name=name, model=model, unicode="0", fold="0",
                           text="source", pattern=name, **{e: count for e in ENGINES})

    host = blocked.Host()
    mismatches = []
    with (root / "events.csv").open("w", newline="") as log, \
         (root / "results.csv").open("w", newline="") as out:
        trace = csv.writer(log)
        trace.writerow(blocked.FIELDS)
        writer = csv.writer(out)
        writer.writerow(["case", "operation", "pattern", "bytes", "expected", "engine",
                         "status", "detail", *[f"ns{i+1}" for i in range(blocked.ROUNDS)]])
        for block in blocked.schedule(cases, ENGINES):
            if block["phase"] != "search":
                continue
            case = cases[block["name"]]
            results = blocked.measure(root, case, block, host, trace)
            for engine, values in results.items():
                writer.writerow([case["name"], case["model"], (inputs / case["pattern"]).read_text(),
                                 len(text), case["rexc"], engine, *values])
                if values[0] != "ok":
                    print(case["name"], engine, *values[:2], file=sys.stderr)
                    if values[0] == "mismatch":
                        mismatches.append((case["name"], engine))
    if mismatches:
        raise RuntimeError(f"Unexpected counts in {mismatches}")


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3])

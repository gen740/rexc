"""Full inventory and isolated four-engine measurements for the pinned rebar tree."""
import argparse
import csv
import hashlib
import json
import re
import subprocess
import sys
import tomllib
from contextlib import ExitStack
from pathlib import Path

import blocked
from suite import REV

OUT = Path("build/full")
ENGINES = dict(rexc="rexc", rust="rust/regex", re2="re2", pcre2="pcre2/jit")
ROUNDS = blocked.ROUNDS
MEASUREMENT_TIMEOUT = blocked.TIMEOUT

# Upstream identifies Unicode 16 by engine on these all-codepoint inputs.
# Use the published Unicode 16 expectation only for these definitions.
# check_unicode.cc independently checks every matched interval with ICU 76.
UNICODE_16 = {
    "unicode/codepoints/letters-one",
    "unicode/codepoints/letters-alt",
    "wild/grapheme/codepoints",
}


def patterns(root, spec):
    if isinstance(spec, str):
        return [spec]
    if isinstance(spec, list):
        return spec
    raw = (root / "regexes" / spec["path"]).read_text()
    mode = spec.get("per-line")
    lines = raw.removesuffix("\n").split("\n") if mode else [raw.strip()]
    if spec.get("literal"):
        lines = [re.sub(r"([\\.+*?()|\[\]{}^$#&~\-])", r"\\\1", p) for p in lines]
    lines = [spec.get("prepend", "") + p + spec.get("append", "") for p in lines]
    return [alternate(lines)] if mode == "alternate" else lines


def alternate(lines):
    return "|".join(f"(?:{p})" for p in lines)


def subject(root, spec):
    if isinstance(spec, str):
        return spec.encode()
    if "path" in spec:
        data = (root / "haystacks" / spec["path"]).read_bytes()
    else:
        data = spec["contents"].encode()
    if spec.get("utf8-lossy"):
        data = data.decode(errors="replace").encode()
    if spec.get("trim"):
        data = data.strip()
    if "line-end" in spec or "line-start" in spec:
        def offset(n):
            pos = 0
            for _ in range(n):
                end = data.find(b"\n", pos)
                if end < 0:
                    return len(data)
                pos = end + 1
            return pos
        end = offset(spec["line-end"]) if "line-end" in spec else len(data)
        data = data[offset(spec.get("line-start", 0)):end]
    return (spec.get("prepend", "").encode() + data * spec.get("repeat", 1)
            + spec.get("append", "").encode())


def expected(count, engine):
    if isinstance(count, int):
        return count
    return next(c["count"] for c in count if re.search(c["engine"], engine))


def store(data):
    key = hashlib.sha256(data).hexdigest()
    dest = OUT / "inputs" / key
    if not dest.exists():
        dest.write_bytes(data)
    return key


def inventory(root):
    folder = root / "definitions"
    for path in sorted(folder.rglob("*.toml")):
        suite = path.relative_to(folder).with_suffix("")
        if suite.parts[0] == "test":
            continue
        for b in tomllib.loads(path.read_text())["bench"]:
            pats = patterns(root, b["regex"])
            # All four bindings expose a single expression. Keep lowered
            # pattern sets identifiable and outside the single-pattern score.
            pat = pats[0] if len(pats) == 1 else alternate(pats)
            name = f"{suite.as_posix()}/{b['name']}"
            if re.search(r"\\(?:[1-9]|k[<']|g[<{])|\(\?P=", pat):
                raise ValueError(f"review possible backreference in {name}")
            data = subject(root, b["haystack"])
            counts = {e: expected(b["count"], label) for e, label in ENGINES.items()}
            if name in UNICODE_16:
                assert b["unicode"] and b["haystack"]["path"] == "unicode/allcodepoints.txt"
                counts["rexc"] = expected(b["count"], "rust/regex")
            yield dict(name=name, model=b["model"], patterns=len(pats),
                       unicode=int(b.get("unicode", False)),
                       fold=int(b.get("case-insensitive", False)),
                       size=len(data), pattern=store(pat.encode()), text=store(data),
                       **counts)


def prepare():
    repo = Path("build/rebar")
    head = subprocess.check_output(["git", "-C", repo, "rev-parse", "HEAD"], text=True)
    if head.strip() != REV:
        sys.exit("Run bench/rebar/suite.py to prepare the pinned checkout.")
    subprocess.run(["git", "-C", repo, "diff", "--quiet", "HEAD", "--", "benchmarks"],
                   check=True)
    (OUT / "inputs").mkdir(parents=True, exist_ok=True)
    rows = list(inventory(repo / "benchmarks"))
    assert len(rows) == len({r["name"] for r in rows}) == 310
    assert sum(r["name"].startswith("curated/") for r in rows) == 52
    with (OUT / "cases.csv").open("w") as f:
        writer = csv.DictWriter(f, list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def native_metric(c):
    if c["model"] == "regex-redux":
        return None  # The upstream pipeline includes construction and execution.
    return "build" if c["model"] == "compile" else "search"


def verified_cases():
    with (OUT / "cases.csv").open() as f:
        rows = list(csv.DictReader(f))
    cases = {c["name"]: c for c in rows}
    if len(rows) != 310 or len(cases) != 310:
        sys.exit("Expected 310 distinct workloads")
    for key in {c[k] for c in rows for k in ("pattern", "text")}:
        if blocked.digest(OUT / "inputs" / key) != key:
            sys.exit("Input digest mismatch")
    return cases


def run(complement=False, output=None):
    cases = verified_cases()
    host = blocked.Host()
    plan = blocked.schedule(cases, ENGINES)
    with ExitStack() as stack:
        log = None
        streams = {complement: sys.stdout}
        if output:
            # Keep a complete, immutable schedule even if the run is interrupted.
            output.mkdir(parents=True)
            meta = blocked.manifest(OUT, plan, host)
            (output / "plan.json").write_text(json.dumps(plan, indent=2))
            (output / "run.json").write_text(json.dumps(meta, indent=2))

            def open_output(name):
                return stack.enter_context((output / name).open("x", newline=""))

            streams = {False: open_output("latest.csv"), True: open_output("complement.csv")}
            events = open_output("events.csv")
            log = csv.writer(events, lineterminator="\n")
            log.writerow(blocked.FIELDS)
        writers = {}
        for extra, stream in streams.items():
            w = writers[extra] = csv.writer(stream, lineterminator="\n")
            w.writerow(["name", *(["metric"] if extra else []), "engine", "status",
                        "detail", *[f"ns{i+1}" for i in range(ROUNDS)]])
        for i, block in enumerate(plan, 1):
            name, phase = block["name"], block["phase"]
            case = cases[name]
            extra = phase != (native_metric(case) or "pipeline")
            if extra not in writers:
                continue
            results = blocked.measure(OUT, case, block, host, log)
            for engine, values in results.items():
                writers[extra].writerow([name, *([phase] if extra else []), engine, *values])
            streams[extra].flush()
            if log:
                events.flush()
            if i % 10 == 0 or i == len(plan):
                print(f"{i}/{len(plan)} {name} {phase}", file=sys.stderr, flush=True)
        if output:
            meta["end"] = host.info()
            (output / "run.json").write_text(json.dumps(meta, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["prepare", "run"])
    parser.add_argument("--complement", action="store_true",
                           help="Time the missing metric and both phases of regex-redux")
    parser.add_argument("--output", type=Path,
                        help="Run both metrics together in a new directory with an audit log")
    args = parser.parse_args()
    if args.output and (args.complement or args.action != "run"):
        parser.error("--output requires run without --complement")
    if args.action == "prepare":
        prepare()
    else:
        run(args.complement, args.output)

"""Exercise the full-suite adapter and cross-check the original 50 cases."""

import argparse
import csv
import subprocess
import tempfile
from pathlib import Path

from full import ENGINES, OUT, UNICODE_16, expected, patterns, subject


def check(tmp, model, regex, text, n, unicode=False, fold=False, code=0):
    p, h = tmp / "pattern", tmp / "text"
    p.write_text(regex)
    h.write_bytes(text)
    for engine in ENGINES:
        args = [OUT / "compare", engine, model, str(int(unicode)), str(int(fold)),
                p, h, str(n), "2"]
        run = subprocess.run(args, capture_output=True, text=True, timeout=10)
        assert run.returncode == code, (args, run.stderr)
        if not code:
            samples = list(map(float, run.stdout.split()))
            assert len(samples) == 2 and min(samples) > 0
        else:
            assert not run.stdout and run.stderr


def check_subset():
    with (OUT / "cases.csv").open() as f:
        cases = {c["name"]: c for c in csv.DictReader(f)}
    with Path("docs/benchmarks/external-cases.csv").open() as f:
        subset = list(csv.DictReader(f))
    assert len(cases) == 310 and len(subset) == 50
    for old in subset:
        row = cases[old["suite"] + "/" + old["name"]]
        pattern = (OUT / "inputs" / row["pattern"]).read_text()
        assert "(?i)" * int(row["fold"]) + pattern == old["pattern"]
        assert row["size"] == old["bytes"] and row["model"] == old["model"]
        assert all(row[e] == old["expected"] for e in ENGINES)
        legacy = Path("build/external") / (old["name"] + ".klv")
        if legacy.exists():
            assert legacy.read_bytes().endswith(
                (OUT / "inputs" / row["text"]).read_bytes() + b"\n"
            )


def check_unicode(exe):
    with (OUT / "cases.csv").open() as f:
        cases = {c["name"]: c for c in csv.DictReader(f)}
    for name in sorted(UNICODE_16):
        c = cases[name]
        args = [exe, OUT / "inputs" / c["pattern"], OUT / "inputs" / c["text"], c["rexc"]]
        if name == "unicode/codepoints/letters-alt":
            args.append(r"[\p{Lowercase}\p{Uppercase}\p{Titlecase_Letter}\p{Modifier_Letter}\p{Other_Letter}]{100}")
        subprocess.run(args, check=True, timeout=60)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--icu", type=Path, help="Path to the ICU 76 span checker")
    args = parser.parse_args()
    if args.icu:
        check_unicode(args.icu)
    check_subset()
    assert expected([{"engine": "^re2$", "count": 2}, {"engine": ".*", "count": 1}],
                    "pcre2/jit") == 1
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        (tmp / "regexes").mkdir()
        (tmp / "regexes/list").write_text("a.b\nx+y\n")
        assert patterns(tmp, dict(path="list", literal=True, prepend="^", append="$",
                                  **{"per-line": "alternate"})) == [r"(?:^a\.b$)|(?:^x\+y$)"]
        assert subject(tmp, {"contents": "a\nb\r\nc", "line-start": 1, "line-end": 2,
                             "repeat": 2, "append": "!"}) == b"b\r\nb\r\n!"
        check(tmp, "count", "a+", b"a\0aaA", 2, fold=True)
        check(tmp, "count", "a|", b"bbb", 4)
        check(tmp, "count-spans", ".", "aあ".encode(), 4, unicode=True)
        check(tmp, "count", ".", "aあ".encode(), 2, unicode=True)
        check(tmp, "count-captures", "(a)(b)?", b"aa ab", 7)
        check(tmp, "grep", "^a$", b"a\r\na\nx\na", 3)
        check(tmp, "grep-captures", "^(a)(b)?", b"aa\r\nab\nx", 5)
        # Missing groups do not participate. Empty groups and group zero do.
        for unicode in (False, True):
            check(tmp, "grep-captures", "^(a)?(b*)$", b"\r\na\nbb\nx\n", 7, unicode=unicode)
            check(tmp, "grep", "^$", b"\n\r\nx\n", 2, unicode=unicode)
        check(tmp, "compile", "aa", b"aaaa", 2)
        check(tmp, "search:compile", "aa", b"aaaa", 2)
        check(tmp, "search:compile", "aa", b"aaaa", 1, code=3)
        check(tmp, "build:count-spans", "aa", b"aaaa", 4)
        check(tmp, "build:count-captures", "(a)(b)?", b"aa ab", 7)
        check(tmp, "build:grep-captures", "^(a)(b)?", b"aa\r\nab\nx", 5)
        check(tmp, "build:grep", "a", b"aa\naa", 4, code=3)
        check(tmp, "compile", "aa", b"aaaa", 1, code=3)
        check(tmp, "count", "a", b"aaa", 4, code=3)
        check(tmp, "count", "(", b"", 0, code=2)
    print("Checked all 50 original inputs and the four engine adapters.")


if __name__ == "__main__":
    main()

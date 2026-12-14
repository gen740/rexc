"""Materialize a fixed, reviewable subset of upstream rebar definitions."""

import csv
import json
import subprocess
import tomllib
from pathlib import Path

REV = "463d00f31887e84c38467805b9e3122c314b9521"
SUITE = {
    "imported/sherlock": """
        name-sherlock name-holmes name-sherlock-holmes name-sherlock-casei
        name-whitespace name-alt1 name-alt2 name-alt3 name-alt4 name-alt5
        no-match-uncommon no-match-common no-match-really-common
        the-lower the-upper the-casei words before-holmes before-after-holmes
        repeated-class-negation ing-suffix ing-suffix-limited-space quotes""",
    "imported/rsc": """
        literal not-literal match-class match-class-in-range
        anchored-literal-short-non-match anchored-literal-long-non-match
        anchored-literal-short-match anchored-literal-long-match one-pass-short
        one-pass-short-not long-needle1 long-needle2
        easy0-32 easy0-1k easy0-32k easy0-1mb""",
    "imported/leipzig": "twain twain-insensitive shing tom-sawyer-huckle-finn ing",
    "imported/mariomka": "email uri ip",
    "curated/06-cloud-flare-redos": "simplified-short simplified-long",
    "curated/09-aws-keys": "quick",
}
# Static runners use a common subset with identical case-sensitive syntax.
STATIC = {
    "name-sherlock",
    "name-holmes",
    "name-whitespace",
    "name-alt3",
    "name-alt4",
    "no-match-common",
    "no-match-uncommon",
    "the-lower",
    "words",
    "before-holmes",
    "ing-suffix",
    "shing",
    "uri",
    "easy0-32",
    "easy0-1mb",
    "match-class",
    "repeated-class-negation",
}


def haystack(root, spec):
    if isinstance(spec, str):
        return spec.encode()
    assert spec.keys() <= {"path", "trim", "append", "utf8-lossy"}
    data = (root / "haystacks" / spec["path"]).read_bytes()
    if spec.get("utf8-lossy"):
        data = data.decode(errors="replace").encode()
    if spec.get("trim"):
        data = data.strip()
    return data + spec.get("append", "").encode()


def klv(key, value):
    if not isinstance(value, bytes):
        value = str(value).encode()
    return f"{key}:{len(value)}:".encode() + value + b"\n"


def generate(root, dest):
    dest.mkdir(parents=True, exist_ok=True)
    with (
        (dest / "cases.csv").open("w") as csvfile,
        (dest / "static.inc").open("w") as inc,
    ):
        writer = csv.writer(csvfile, lineterminator="\n")
        writer.writerow(
            ["suite", "name", "model", "pattern", "bytes", "expected", "static"]
        )
        used = set()
        for suite, names in SUITE.items():
            src = root / "definitions" / (suite + ".toml")
            cases = {b["name"]: b for b in tomllib.loads(src.read_text())["bench"]}
            for name in names.split():
                b = cases[name]
                assert name not in used and not b.get("unicode")
                used.add(name)
                text = haystack(root, b["haystack"])
                count = b["count"]
                if isinstance(count, list):
                    count = next(x["count"] for x in count if x["engine"] == ".*")
                pat = b["regex"]
                fold = b.get("case-insensitive", False)
                if name in STATIC:
                    assert not fold and b["model"] != "grep"
                    print(f"ENTRY({json.dumps(name)}, {json.dumps(pat)})", file=inc)
                writer.writerow(
                    [
                        suite,
                        name,
                        b["model"],
                        "(?i)" * fold + pat,
                        len(text),
                        count,
                        int(name in STATIC),
                    ]
                )
                params = {
                    "name": name,
                    "model": b["model"],
                    "pattern": pat,
                    "case-insensitive": str(fold).lower(),
                    "unicode": "false",
                    "max-iters": 10000,
                    "max-warmup-iters": 1,
                    "max-time": 8000000,
                    "max-warmup-time": 8000000,
                    "haystack": text,
                }
                (dest / (name + ".klv")).write_bytes(
                    b"".join(klv(k, v) for k, v in params.items())
                )
        assert STATIC <= used


if __name__ == "__main__":
    repo = Path("build/rebar")
    if not repo.exists():
        subprocess.run(["git", "init", str(repo)], check=True)
        subprocess.run(
            [
                "git",
                "-C",
                str(repo),
                "fetch",
                "--depth=1",
                "https://github.com/BurntSushi/rebar.git",
                REV,
            ],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(repo), "checkout", "--detach", REV], check=True
        )
    if (
        subprocess.check_output(
            ["git", "-C", str(repo), "rev-parse", "HEAD"], text=True
        ).strip()
        != REV
    ):
        raise SystemExit("Unexpected rebar checkout")
    generate(repo / "benchmarks", Path("build/external"))

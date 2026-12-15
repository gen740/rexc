"""Full inventory and isolated four-engine measurements for the pinned rebar tree."""
import argparse
import csv
import hashlib
import random
import re
import subprocess
import sys
import tomllib
from pathlib import Path

from suite import REV

OUT = Path("build/full")
ENGINES = dict(rexc="rexc", rust="rust/regex", re2="re2", pcre2="pcre2/jit")
ROUNDS = 7
MEASUREMENT_TIMEOUT = 10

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


def run(subset=None, complement=False):
    with (OUT / "cases.csv").open() as f:
        cases = list(csv.DictReader(f))
    for key in {c[k] for c in cases for k in ("pattern", "text")}:
        if hashlib.sha256((OUT / "inputs" / key).read_bytes()).hexdigest() != key:
            sys.exit("Input digest mismatch")
    if subset:
        def names_for(plan):
            return set(Path(__file__).with_name(plan + "-cases.txt").read_text().splitlines())
        if subset in ("iterator", "gaps", "cache"):
            with Path("docs/benchmarks/external-cases.csv").open() as f:
                names = {r["suite"] + "/" + r["name"] for r in csv.DictReader(f)}
            names |= names_for(subset)
            if subset == "iterator":
                names |= names_for("prefix")
        else:
            names = names_for(subset)
        cases = [c for c in cases if c["name"] in names]
        assert len(cases) == len(names)
    rng = random.Random(20261215)
    out = csv.writer(sys.stdout, lineterminator="\n")
    extra = ["metric"] if complement else []
    out.writerow(["name", *extra, "engine", "status", "detail", *[f"ns{i+1}" for i in range(ROUNDS)]])
    rng.shuffle(cases)
    for i, c in enumerate(cases):
        engines = list(ENGINES)
        rng.shuffle(engines)
        metrics = [""]
        if complement:
            metrics = [m for m in ("build", "search") if m != native_metric(c)]
        for metric in metrics:
            for e in engines:
                model = metric + ":" + c["model"] if metric else c["model"]
                args = [OUT / "compare", e, model, c["unicode"], c["fold"],
                        OUT / "inputs" / c["pattern"], OUT / "inputs" / c["text"],
                        c[e], str(ROUNDS)]
                samples = [""] * ROUNDS
                try:
                    p = subprocess.run(args, capture_output=True, timeout=MEASUREMENT_TIMEOUT)
                    status = {0: "ok", 2: "rejected", 3: "mismatch", 4: "limit"}.get(
                        p.returncode, "error")
                    detail = p.stderr.decode(errors="replace").strip().splitlines()
                    detail = detail[-1][:180] if detail else ""
                    if status == "error":
                        detail = f"exit {p.returncode} {detail}"
                    if status == "ok":
                        samples = p.stdout.decode().split()
                        assert len(samples) == ROUNDS and all(float(t) > 0 for t in samples)
                except subprocess.TimeoutExpired:
                    status, detail = "timeout", f"{MEASUREMENT_TIMEOUT} s including validation and samples"
                out.writerow([c["name"], *([metric] if metric else []), e, status, detail, *samples])
                sys.stdout.flush()
        if (i + 1) % 10 == 0:
            print(i + 1, c["name"], file=sys.stderr, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["prepare", "run"])
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--complement", action="store_true",
                           help="Time the missing metric and both phases of regex-redux")
    selection.add_argument("--cache", dest="subset", action="store_const", const="cache",
                           help="Check all eight lazy searches and repeat the original 50")
    selection.add_argument("--gaps", dest="subset", action="store_const", const="gaps",
                           help="Retest the 54 largest gaps and repeat the original 50")
    selection.add_argument("--iterator", dest="subset", action="store_const", const="iterator",
                           help="Check iterator scratch reuse and repeat the original 50")
    selection.add_argument("--bounds", dest="subset", action="store_const", const="bounds",
                           help="Repeat workloads with wide bounded repetitions")
    selection.add_argument("--follow-up", dest="subset", action="store_const", const="prefix",
                        help="Repeat the cases selected by the new prefix and span plans")
    args = parser.parse_args()
    if args.action == "prepare":
        prepare()
    else:
        run(args.subset, args.complement)

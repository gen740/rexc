"""Vary input shape around large Rebar wins. Run with the full Rebar binary."""

import csv
import json
import re
import shutil
import sys
from pathlib import Path
from statistics import median

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "rebar"))
import blocked
from blocked_report import score
from full import ENGINES


def workloads(manifest):
    """Probe pinned expressions and nearby variants against known outputs."""
    with manifest.open() as f:
        patterns = {r["name"]: (manifest.parent / "inputs" / r["pattern"]).read_bytes()
                    for r in csv.DictReader(f)}

    for scale, width in [(1, 100), (2, 200)]:
        pattern = patterns[f"slow/quadratic-regex-{scale}x"]
        assert pattern == f"(?:A+){{{width}}}|".encode()
        for n in [width - 2, width - 1, width, width + 1, 10000]:
            # All engines must return the same aggregate. Spans avoid
            # counting the empty match adjacent to a nonempty one.
            op = "count" if n < width else "count-spans"
            yield f"repeat-{width}/run-{n}", pattern, b"A" * n, op, n + 1 if n < width else n
        for n in [width - 2, width - 1, width, width + 1]:
            part = b"A" * n + b"B"
            op = "count" if n < width else "count-spans"
            yield (f"repeat-{width}/split-{n}", pattern, part * 50, op,
                   len(part) * 50 + 1 if n < width else n * 50)

    # Vary the alphabet and the repetition, including the fallback arm.
    for tag, pattern in [
        ("class", rb"(?:[A-C]+){64}|"),
        ("fixed", rb"[A-C]{64}|"),
        ("bounded", rb"[A-C]{64,68}|"),
        ("optional", rb"(?:(?:[A-C]+){64})?"),
        ("without-empty", rb"(?:[A-C]+){64}"),
    ]:
        for n in (63, 65):
            text = ((b"ABC" * 22)[:n] + b"!") * 32
            op = "count-spans" if n >= 64 else "count"
            expected = (64 if tag == "fixed" else n) * 32 if n >= 64 else (
                0 if tag == "without-empty" else len(text) + 1)
            yield f"{tag}/{n}", pattern, text, op, expected

    # Python's byte matcher is an independent oracle for these expressions.
    for family, name, pieces in [
        ("needle", "imported/rsc/long-needle2",
         [b"b", b"ba", b"b" * 29 + b"a", b"b" * 30 + b"a"]),
        ("suffix", "reported/i13-subset-regex/huge-ascii",
         [b"a", b"x", b"ax", b"a" * 81 + b"x", b"a" * 80 + b"x", b"a" * 80 + b"ux"]),
        ("suffix-set", "reported/i13-subset-regex/huge-ascii-nosuffixlit",
         [b"x", b"a\xff", b"a" * 81 + b"\xff", b"a" * 80 + b"\xff"]),
        ("reverse", "opt/reverse-inner/no-quadratic-forward",
         [b"efghijklmnopq", b"xefghijklmnopqabcZ", b"xefghijklmnopqabc"]),
        ("greedy", "curated/14-quadratic/10x", [b"A", b"A!", b"A\n", b"A" * 256 + b"!"]),
        ("separator", "curated/06-cloud-flare-redos/simplified-long",
         [b"a", b"a=", b"a=\n", b"a" * 80 + b"\n"]),
        ("word", "curated/08-words/long-english",
         [b"x" * n + b" " for n in (11, 12, 13, 256)]),
    ]:
        pattern = patterns[name]
        for i, piece in enumerate(pieces):
            size = 2048 if family in ("separator", "greedy") else 32768
            text = piece * (size // len(piece))
            # Avoid quadratic backtracking in the reference implementation.
            if family == "separator":
                assert pattern == b".*.*=.*"
                count = sum(b"=" in line for line in text.split(b"\n"))
            else:
                count = sum(1 for _ in re.finditer(pattern, text))
            if family == "needle":
                yield f"{family}/{i}", pattern, text, "count-spans", count * len(pattern)
            else:
                yield f"{family}/{i}", pattern, text, "count", count

    # Keep the original byte or Unicode mode. A non-ASCII interior
    # consumes one scalar per repetition in the Unicode cases.
    for label, width in [("big-ascii", 23), ("original-unicode", 13),
                         ("big-unicode", 23), ("huge-unicode", 80)]:
        pattern = patterns["reported/i13-subset-regex/" + label]
        fill = "猫" if label.endswith("unicode") else "c"
        for i, piece in enumerate(["x", "ax", "a" * (width + 1) + "x",
                                   "a" * width + "x", "a" + fill * width + "x",
                                   "a" + fill * (width - 1) + "ux"]):
            text = piece * (32768 // len(piece.encode()))
            count = sum(1 for _ in re.finditer(pattern.decode(), text))
            yield f"{label}/{i}", pattern, text.encode(), "count", count

    # Known scalar and grapheme counts for controlled Unicode sequences.
    for family, name, units in [
        ("letters", "unicode/codepoints/letters-alt",
         [("Z", 1), ("5", 0), ("漢あ", 2), ("ЖΣ", 2), ("a\u0301", 1)]),
        ("graphemes", "wild/grapheme/source-code",
         [("Z", 1), ("漢あ", 2), ("a\u0301", 1), ("\r\n", 1), ("😀", 1)]),
    ]:
        for i, (unit, expected) in enumerate(units):
            count = expected * 4096
            if family == "letters":
                assert patterns[name].endswith(b"{100}")
                count = 0 if "\u0301" in unit else count // 100
            yield f"{family}/{i}", patterns[name], unit.encode() * 4096, "count", count

    # Hold the byte length constant across encodings. Each unit below is
    # one grapheme. Pad with standalone ASCII to reach exact boundaries.
    for label, unit in [("ascii", "Z"), ("acute", "a\u0301"),
                        ("marks", "a\u0301\u0301"), ("zwj", "👩\u200d💻"),
                        ("crlf", "\r\n")]:
        data = unit.encode()
        for size in (255, 257, 4095, 4096, 16384):
            repeats, pad = divmod(size, len(data))
            yield (f"graphemes/{label}-{size}", patterns["wild/grapheme/source-code"],
                   data * repeats + b"X" * pad, "count", repeats + pad)


def main(binary, dest, manifest):
    inputs = dest / "inputs"
    inputs.mkdir(parents=True)
    shutil.copy2(binary, dest / "compare")
    cases = {}
    for name, pattern, text, op, expected in workloads(manifest):
        token = name.replace("/", "-")
        if (inputs / token).exists() or (inputs / (token + ".txt")).exists():
            raise ValueError(f"Duplicate workload or input file for {name}")
        (inputs / token).write_bytes(pattern)
        (inputs / (token + ".txt")).write_bytes(text)
        unicode = name.startswith(("letters/", "graphemes/")) or "-unicode/" in name
        cases[name] = dict(name=name, model=op, unicode=str(int(unicode)), fold="0",
                           pattern=token, text=token + ".txt", size=len(text),
                           **{e: str(expected) for e in ENGINES})
    with (dest / "cases.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(next(iter(cases.values()))))
        writer.writeheader()
        writer.writerows(cases.values())
    host = blocked.Host()
    plan = [b for b in blocked.schedule(cases, ENGINES) if b["phase"] == "search"]
    run = blocked.manifest(dest, plan, host)
    run["sources"]["perturb.py"] = blocked.digest(Path(__file__))
    run["rebar_cases"] = blocked.digest(manifest)
    errors = []
    gaps = []
    timeout_wins = []
    with (dest / "events.csv").open("w", newline="") as log, \
         (dest / "results.csv").open("w", newline="") as out:
        trace = csv.writer(log)
        trace.writerow(blocked.FIELDS)
        writer = csv.writer(out)
        writer.writerow(["case", "operation", "bytes", "expected", "engine",
                         "status", "detail", *[f"ns{i+1}" for i in range(blocked.ROUNDS)]])
        for block in plan:
            case = cases[block["name"]]
            results = blocked.measure(dest, case, block, host, trace)
            for engine, values in results.items():
                writer.writerow([case["name"], case["model"], case["size"],
                                 case["rexc"], engine, *values])
                if values[0] == "mismatch" or (engine == "rexc" and values[0] != "ok"):
                    errors.append((case["name"], engine, values[:2]))
            cells = []
            for engine in ENGINES:
                status, _, *samples = results[engine]
                cell = {"status": status}
                if status == "ok":
                    cell["s"] = list(map(float, samples))
                    cell["t"] = median(cell["s"])
                cells.append(cell)
            print(case["name"], *(f"{k} {c['t']:.1f}" if "t" in c
                                  else f"{k} {c['status']}" for k, c in zip(ENGINES, cells)),
                  flush=True)
            verdict = score({"cells": cells}, case)
            if verdict.get("timeout_win"):
                timeout_wins.append(case["name"])
            elif "peer" in verdict:
                peer = verdict["peer"]
                gaps.append((cells[0]["t"] / cells[peer]["t"], case["name"], list(ENGINES)[peer]))
    with (dest / "gaps.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["rexc_over_peer", "case", "fastest_peer"])
        writer.writerows(sorted(gaps, reverse=True))
    run["end"] = host.info()
    run["workloads"] = len(cases)
    run["compared"] = len(gaps)
    run["timeout_wins"] = timeout_wins
    run["wins"] = sum(ratio < 1 for ratio, _, _ in gaps) + len(timeout_wins)
    run["errors"] = errors
    (dest / "run.json").write_text(json.dumps(run, indent=2) + "\n")
    print(f"{run['wins']}/{len(cases)} wins, {len(timeout_wins)} by timeout, "
          f"{len(gaps)} with a measured peer")
    if errors:
        raise RuntimeError(errors)


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]), Path("build/full/cases.csv"))

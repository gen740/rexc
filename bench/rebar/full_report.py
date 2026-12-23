"""Validate both Rebar phases per CPU and render the standalone report."""
import argparse
import csv
import gzip
import hashlib
import json
import math
import re
import statistics
from pathlib import Path

import heap
from full import ENGINES, MEASUREMENT_TIMEOUT, REV, ROUNDS, native_metric

OUT = Path("docs/benchmarks")
HERE = Path(__file__).parent
SAMPLES = [f"ns{i + 1}" for i in range(ROUNDS)]


def read(file, directory=OUT):
    with (directory / file).open(newline="") as f:
        return list(csv.DictReader(f))


def heap_results(cases, rows):
    """Only compare the same validated workloads across all four engines."""
    singles = heap.single_cases(cases)
    table = {name: {} for name in singles}
    for row in rows:
        name, engine = row["name"], row["engine"]
        case = singles[name]
        assert engine in ENGINES and engine not in table[name]
        assert all(row[k] == case[k] for k in ("pattern", "text"))
        assert row["expected"] == case[engine] and int(row["scans"]) == heap.SCANS
        sizes = [row[k] for k in heap.SIZES]
        if row["status"] == "ok":
            values = list(map(int, sizes))
            assert all(n >= 0 for n in values)
            table[name][engine] = values
        else:
            assert row["status"] in {*heap.FAILURES.values(), "timeout"} and not any(sizes)
            table[name][engine] = None
    assert all(group.keys() == ENGINES.keys() for group in table.values())
    common = {name: [group[e] for e in ENGINES] for name, group in table.items()
              if all(group.values()) and len({singles[name][e] for e in ENGINES}) == 1}
    assert common
    medians = [[statistics.median(column) for column in zip(*values)]
               for values in zip(*common.values())]
    return common, medians, len(singles)


def measurements(prefix, cases, directory=OUT):
    # Validate each pass independently. The upstream redux total is retained
    # in the raw download but cannot stand in for either phase.
    results = {(name, phase): {} for name, c in cases.items()
               for phase in ("build", "search", native_metric(c))}
    for file, extra in [("latest.csv", False), ("complement.csv", True)]:
        for row in read(prefix + file, directory):
            name = row["name"]
            native = native_metric(cases[name])
            phase = row["metric"] if extra else native
            if extra:
                assert phase in ("build", "search") and phase != native
            match = results[name, phase]
            engine = row["engine"]
            status = row["status"]
            assert engine in ENGINES and engine not in match
            samples = [row[key] for key in SAMPLES]
            if status == "ok":
                times = list(map(float, samples))
                assert all(math.isfinite(t) and t > 0 for t in times)
                match[engine] = statistics.median(times)
            else:
                assert not any(samples) and row["detail"]
                assert status in {"rejected", "mismatch", "timeout", "limit", "error"}
                match[engine] = [status, row["detail"]]
    assert all(m.keys() == ENGINES.keys() for m in results.values())
    return results


def static_times(file, cases):
    table = {name: {} for name in cases}
    units = {}
    for row in read(file):
        name, engine = row["name"], row["engine"]
        assert engine in {"static", "ctre"} and engine not in table[name]
        status = row["status"]
        key = row["unit"]
        assert key.startswith(engine + "-")
        build = int(row["build_ns"]) if row["build_ns"] else None
        assert build is None or build > 0
        assert units.setdefault(key, build) == build
        values = [row[k] for k in SAMPLES]
        if status == "ok":
            times = list(map(float, values))
            assert build and all(math.isfinite(t) and t > 0 for t in times)
            result = statistics.median(times)
        else:
            assert not any(values)
            assert status in {"rejected", "limit", "build timeout", "link error",
                              "error", "timeout", "mismatch"}
            result = [status, row["detail"] or "No validated result"]
        table[name][engine] = (build, result)
    assert all(len(v) == 2 for v in table.values())
    return {
        name: dict(cost=[row[k][0] for k in ("static", "ctre")],
                   search=[row[k][1] for k in ("static", "ctre")])
        for name, row in table.items()
    }


def patterns(rows, refresh):
    # The report must also build on CI without the upstream haystacks.
    # Keep one copy of each transformed pattern, keyed by its manifest digest.
    archive = HERE / "patterns.json.gz"
    keys = sorted({c["pattern"] for c in rows})
    if refresh:
        inputs = Path("build/full/inputs")
        data = {key: (inputs / key).read_bytes().decode("utf-8") for key in keys}
    else:
        data = json.loads(gzip.decompress(archive.read_bytes()))
    assert sorted(data) == keys
    for key, pattern in data.items():
        assert hashlib.sha256(pattern.encode()).hexdigest() == key
    if refresh:
        archive.write_bytes(gzip.compress(json.dumps(data).encode(), mtime=0))

    # Regex-redux has no single manifest expression. Extract each SCAN in
    # pipeline order from the static adapter, including the two raw literals.
    source = (HERE / "static_redux.hh").read_text()
    steps = re.findall(r'SCAN\((?:R"\((.*?)\)"|"([^"\\]*)")\)', source)
    assert len(steps) == 15
    indices = {key: i for i, key in enumerate(keys)}
    return [data[key] for key in keys], [a or b for a, b in steps], indices


def js(value):
    # An expression may contain a literal closing script tag.
    return json.dumps(value, ensure_ascii=True, separators=(",", ":")).replace("<", r"\u003c")


def pattern_note(source, case):
    # A dictionary can be supplied as a single alternation or a set.
    size = len(source.encode()) + (4 if int(case["fold"]) else 0)
    if size < 1024:
        return ""
    if source.startswith("(?:") and source.endswith(")"):
        words = source[3:-1].split(")|(?:")
        if len(words) >= 1000 and not re.search(r"[.\\^$*+?{}()\[\]|]", "".join(words)):
            return f"Large dictionary · {len(words):,} alternatives"
    if int(case["patterns"]) > 1:
        return f"Large pattern set · {int(case['patterns']):,} rules"
    if re.search(r"\[(?:\\.|[^\]\\]){1024,}\]", source):
        return f"Large character class · {size:,} pattern bytes"
    return f"Long pattern · {size:,} bytes"


def render(refresh=False):
    rows = read("full-cases.csv")
    cases = {r["name"]: r for r in rows}
    assert len(rows) == len(cases) == 310
    legacy = {r["suite"] + "/" + r["name"] for r in read("external-cases.csv")}
    assert len(legacy) == 50 and legacy <= cases.keys()

    expressions, redux, indices = patterns(rows, refresh)
    dataset = []
    for name, c in cases.items():
        dataset.append(dict(name=name, pattern=indices[c["pattern"]], model=c["model"],
                            note=pattern_note(expressions[indices[c["pattern"]]], c),
                            size=int(c["size"]), patterns=int(c["patterns"]),
                            unicode=int(c["unicode"]), fold=int(c["fold"]),
                            expected=[int(c[e]) for e in ENGINES]))
    for arch, prefix in [("arm", ""), ("intel", "x86-")]:
        timings = measurements(prefix, cases)
        for r in dataset:
            r[arch] = {view: [timings[r["name"], phase][e] for e in ENGINES]
                       for view, phase in [("compile", "build"), ("scan", "search")]}

    for arch, file in [("arm", "static-time.csv"), ("intel", "x86-static-time.csv")]:
        timings = static_times(file, cases)
        for r in dataset:
            r.setdefault("fixed", {})[arch] = timings[r["name"]]

    common, medians, attempted = heap_results(cases, read("heap.csv"))
    for r in dataset:
        if r["name"] in common:
            r["heap"] = common[r["name"]]
    html = (HERE / "full.html").read_text()
    html = html.replace("{{HEAP_MEDIANS}}", js(medians))
    html = html.replace("{{JITTED}}", str(sum(row[0][2] > 0 for row in common.values())))
    html = html.replace("{{COMMON}}", str(len(common))).replace("{{SINGLES}}", str(attempted))
    html = html.replace("{{TIMEOUT}}", str(MEASUREMENT_TIMEOUT))
    html = html.replace("{{REV}}", REV).replace("{{THEME}}", Path("tools/theme.css").read_text())
    html = html.replace("{{DATA}}", js(dataset)).replace("{{REDUX}}", js(redux))
    (OUT / "full.html").write_text(html.replace("{{EXPRESSIONS}}", js(expressions)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--refresh-patterns", action="store_true",
                        help="Rebuild the pattern snapshot from verified Rebar inputs")
    render(parser.parse_args().refresh_patterns)

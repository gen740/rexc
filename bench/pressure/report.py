"""Validate both matrices before embedding a compact offline chart payload."""
from collections import OrderedDict
import json
from math import isfinite
from pathlib import Path

from .run import ENGINES, FIELDS, LENGTHS

ROOT = Path(__file__).parent
OUTCOMES = ("hit", "miss")
SPAN_CASES = {"greedy_tags", "lazy_tags", "split_tags", "star", "optional", "branch"}
STOPS = {"limit", "timeout", "SIGSEGV", "SIGABRT", "SIGBUS"}


def load(rows, keys, names):
    data = {}
    for row in rows:
        assert tuple(row) == FIELDS
        key = row["case"]
        info = (row["family"], row["pattern"], int(row["groups"]))
        assert keys.setdefault(key, info) == info
        cell = key, row["input"], row["engine"], int(row["n"])
        assert cell not in data
        data[cell] = row
    assert len(keys) == 20
    assert len(data) == len(keys) * len(names) * len(LENGTHS) * 2
    for key in keys:
        for outcome in OUTCOMES:
            for name in names:
                stopped = False
                for n in LENGTHS:
                    r = data[key, outcome, name, n]
                    status = r["status"]
                    assert status in STOPS | {"ok", "groups", "mismatch", "skipped"}
                    assert (status == "skipped") == stopped
                    stopped |= status in STOPS
                    if name.startswith("rexc"):
                        assert status == "ok"
                    if status in {"ok", "groups"}:
                        ns = float(r["median_ns"])
                        assert isfinite(ns) and ns > 0
                        if status == "groups":
                            assert keys[key][2] and outcome == "hit"
                    else:
                        assert not r["median_ns"]
                    counters = [r[f] for f in FIELDS[9:]]
                    if name.startswith("rexc"):
                        assert all(int(x) >= 0 for x in counters)
                        assert int(r["fallback"]) <= 1
                        assert int(r["resume_at"]) <= int(r["fallback_at"]) <= n + 2
                        assert int(r["bytes_copied"]) == int(r["copies"]) * 16 * (keys[key][2] + 1)
                    else:
                        assert not any(counters)
    return data


def render(read, hosts):
    keys = OrderedDict()
    matrices = []
    for arch, cpu, prefix in hosts:
        data = load(read(prefix+"pressure.csv"), keys, ENGINES)
        old = load(read(prefix+"pressure-before.csv"), keys, ENGINES[:2])
        result = {}
        for key in keys:
            result[key] = {}
            for outcome in OUTCOMES:
                def series(name):
                    for n in LENGTHS:
                        row = data[key, outcome, name, n]
                        status = row["status"]
                        if status in ("ok", "groups"):
                            yield float(row["median_ns"]) * (-1 if status == "groups" else 1)
                        else:
                            yield status

                def point(row):
                    return [float(row["median_ns"]), *[int(row[f]) for f in
                            ("copies", "bytes_copied", "fallback", "fallback_at", "resume_at", "lazy_steps", "visits")]]

                diagnostics = []
                for name in ENGINES[:2]:
                    pairs = []
                    for n in LENGTHS:
                        cell = key, outcome, name, n
                        before, after = point(old[cell]), point(data[cell])
                        if outcome == "hit" and key in SPAN_CASES:
                            assert after[7] == after[1] == 0
                        if outcome == "miss" and keys[key][2] and n <= 256:
                            assert after[7] == after[1] == 0
                        if key in ("cache", "cache_late"):
                            assert after[3] == after[6] == 0
                        if key == "cache_overflow" and n == LENGTHS[-1]:
                            assert before[3] == after[3] == 1
                            assert before[4] == before[5] == after[4] == after[5] > 0
                            assert after[6] < n // 4
                        if key == "choice_periodic" and n == LENGTHS[-1]:
                            assert after[1] < before[1] // 10
                        pairs.append([before, after])
                    diagnostics.append(pairs)
                result[key][outcome] = [[list(series(e)) for e in ENGINES], diagnostics]
        matrices.append(result)
    order = [line.split(", ")[1] for line in (ROOT / "cases.inc").read_text().splitlines()
             if line.startswith("CASE(")]
    assert set(order) == set(keys)
    keys = {key: keys[key] for key in order}
    payload = dict(engines=ENGINES, lengths=LENGTHS, cases=keys, hosts=matrices)
    raw = json.dumps(payload, separators=(",", ":")).replace("<", r"\u003c")
    return (ROOT / "panel.html").read_text().replace("__DATA__", raw)

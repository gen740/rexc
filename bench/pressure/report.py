"""Validate both matrices before embedding a compact offline chart payload."""
from collections import OrderedDict
import json
from math import isfinite
from pathlib import Path

from .run import ENGINES, FIELDS, LENGTHS

ROOT = Path(__file__).parent
OUTCOMES = ("hit", "miss")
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
    assert len(keys) == 18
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
                    if name == "rexc dynamic":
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
        old = load(read(prefix+"pressure-before.csv"), keys, ("rexc dynamic",))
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

                last = key, outcome, "rexc dynamic", LENGTHS[-1]
                def point(row):
                    return [float(row["median_ns"]), *[int(row[f]) for f in
                            ("copies", "bytes_copied", "fallback", "fallback_at", "resume_at")]]
                before, after = point(old[last]), point(data[last])
                if key == "cache_late":
                    assert before[3] and after[3] and before[4] > before[5]
                    assert after[4] == after[5] > 0
                result[key][outcome] = [[list(series(e)) for e in ENGINES], before, after]
        matrices.append(result)
    order = [line.split(", ")[1] for line in (ROOT / "cases.inc").read_text().splitlines()
             if line.startswith("CASE(")]
    assert set(order) == set(keys)
    keys = {key: keys[key] for key in order}
    payload = dict(engines=ENGINES, lengths=LENGTHS, cases=keys, hosts=matrices)
    raw = json.dumps(payload, separators=(",", ":")).replace("<", r"\u003c")
    return (ROOT / "panel.html").read_text().replace("__DATA__", raw)

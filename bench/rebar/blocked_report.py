"""Check two complete execution traces and publish a self-contained runtime report."""

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
from statistics import median

import blocked
from full import ENGINES, OUT, REV, ROUNDS, native_metric
from full_report import HERE, js, measurements, patterns, read


def check(condition, message):
    if not condition:
        raise ValueError(message)


def read_cell(trace, block, values):
    """Replay the saved order. A failed worker cannot return or contribute a time."""
    key = (block["name"], block["phase"])
    status = dict.fromkeys(ENGINES, "ok")
    loops, samples, clocks = {}, {e: [] for e in ENGINES}, {e: [] for e in ENGINES}
    for r, order in enumerate([block["setup"], *block["rounds"]]):
        for pos, engine in enumerate(order, 1):
            if status[engine] != "ok":
                continue
            event = next(trace, None)
            expected = (*key, str(r), str(pos), engine)
            check(event and tuple(event[k] for k in blocked.FIELDS[:5]) == expected,
                  f"Unexpected turn, expected {expected}")
            status[engine] = event["status"]
            if event["status"] != "ok":
                check(not event["ns"], f"Timing for failed turn {expected}")
                continue
            n = int(event["loops"])
            check(n > 0 and n == loops.setdefault(engine, n), f"Batch changed at {expected}")
            check(key[1] != "build" or n == 1, "Expected one build per turn")
            if not r:
                check(not event["ns"], "Warm-up counted as a sample")
                continue
            samples[engine].append(float(event["ns"]))
            if event["before_khz"]:
                clocks[engine].append([int(event[k]) if event[k] else None
                                       for k in ("before_khz", "after_khz", "before_mc", "after_mc")])
    cells = []
    for e in ENGINES:
        row = values[e]
        if status[e] == "ok":
            check(len(samples[e]) == ROUNDS and all(t > 0 and math.isfinite(t) for t in samples[e]),
                  f"Incomplete samples for {key} {e}")
            check(samples[e] == [float(row[f"ns{i+1}"]) for i in range(ROUNDS)],
                  f"Log and CSV disagree for {key} {e}")
        check(status[e] == row["status"], f"Wrong status for {key} {e}")
        cells.append(dict(s=samples[e], loops=loops.get(e), why=row["detail"],
                          status=status[e], clock=clocks[e]))
    return cells


def verify(folder, cases, manifest=OUT / "cases.csv"):
    meta = json.loads((folder / "run.json").read_text())
    plan = json.loads((folder / "plan.json").read_text())
    check("end" in meta and meta["start"]["affinity"] == meta["end"]["affinity"],
          "Incomplete run or changed CPU affinity")
    check(meta["inputs"] == blocked.digest(manifest), "Manifest mismatch")
    check(meta["seed"] == blocked.SEED and meta["rounds"] == ROUNDS and
          meta["timeout_s"] == blocked.TIMEOUT and meta["cooldown_s"] == blocked.COOLDOWN,
          "Protocol mismatch")
    check(len(cases) == 310 and plan == blocked.schedule(cases, ENGINES), "Wrong schedule")
    check(meta["schedule"] == hashlib.sha256(json.dumps(plan, sort_keys=True).encode()).hexdigest(),
          "Schedule changed")
    # Preserve the established raw CSV format, including the upstream pipeline.
    ref = measurements("", cases, folder)
    rows = {}
    for extra, file in [(False, "latest.csv"), (True, "complement.csv")]:
        for r in read(file, folder):
            q = cases[r["name"]]
            phase = r["metric"] if extra else (native_metric(q) or "pipeline")
            rows.setdefault((r["name"], phase), {})[r["engine"]] = r
    events = read("events.csv", folder)
    trace = iter(events)
    data = {"search": {}, "build": {}}
    for block in plan:
        name, phase = block["name"], block["phase"]
        cells = read_cell(trace, block, rows.pop((name, phase)))
        for engine, cell in zip(ENGINES, cells):
            if cell["status"] == "ok":
                cell["t"] = t = median(cell["s"])
                cell["mad"] = median(abs(v-t) for v in cell["s"]) / t
                check(t == ref[name, None if phase == "pipeline" else phase][engine],
                      "CSV median mismatch")
        if phase != "pipeline":
            order = [[list(ENGINES).index(e) for e in r] for r in block["rounds"]]
            data[phase][name] = dict(cells=cells, order=order)
    check(not rows and next(trace, None) is None, "Extra results or turns")
    meta["system"] = blocked.read(folder / "system.txt") or meta["start"]["platform"]
    meta["events"] = len(events)
    return data, meta


def score(row, case):
    cells = row["cells"]
    eligible = [i for i, cell in enumerate(cells) if cell["status"] == "ok"]
    peers = [i for i in eligible if i]
    if 0 not in eligible:
        return {"result": "failed"}
    if not peers:
        if len(cells) > 1 and all(c["status"] == "timeout" for c in cells[1:]):
            return {"result": "win", "timeout_win": True}
        return {"result": "unopposed"}
    best = min(peers, key=lambda i: cells[i]["t"])
    t, peer = cells[0]["t"], cells[best]["t"]
    paired = sum(x < min(cells[i]["s"][j] for i in peers) for j, x in enumerate(cells[0]["s"]))
    comparable = [i for i in peers if case[list(ENGINES)[i]] == case["rexc"]]
    return dict(result="win" if t < peer else "loss" if t > peer else "tie",
                peer=best, speedup=peer / t, turns=paired,
                same=bool(comparable) and all(t < cells[i]["t"] for i in comparable))


def summarize(dest, arch, data, cases):
    with (dest / f"{arch}-summary.csv").open("w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["name", "phase", "rexc_result", "fastest_peer", "peer_over_rexc",
                    "rexc_round_wins", "same_count_win"] +
                   [e + suffix for e in ENGINES for suffix in ["_status", "_ns", "_mad_pct"]])
        for phase in ("search", "build"):
            for name, case in cases.items():
                row = data[phase][name]
                row.update(score(row, case))
                fields = []
                for c in row["cells"]:
                    fields.extend([c["status"], c.get("t", ""), 100*c["mad"] if "t" in c else ""])
                w.writerow([name, phase, row["result"],
                            list(ENGINES)[row["peer"]] if "peer" in row else "",
                            row.get("speedup", ""), row.get("turns", ""), int(row.get("same", False)),
                            *fields])
            results = list(data[phase].values())
            complete = sum("t" in c for x in results for c in x["cells"])
            wins = sum(x["result"] == "win" for x in results)
            passed = sum("t" in x["cells"][0] for x in results)
            print(arch, phase, f"{wins}/310 wins, {passed}/310 validated, {complete} complete cells")


def report(arm, intel, dest, manifest=OUT / "cases.csv"):
    rows = read(manifest.name, manifest.parent)
    cases = {c["name"]: c for c in rows}
    check(len(rows) == len(cases) == 310, "Expected 310 unique definitions")
    data, hosts = {}, {}
    for arch, src in (("arm", arm), ("intel", intel)):
        data[arch], hosts[arch] = verify(src, cases, manifest)
    for field in ("headers", "sources", "inputs", "schedule", "timeout_s", "cooldown_s"):
        check(hosts["arm"][field] == hosts["intel"][field], f"Different {field}")
    check("arm64" in hosts["arm"]["start"]["platform"].lower() or
          "aarch64" in hosts["arm"]["start"]["platform"].lower(), "Expected ARM64")
    check("x86_64" in hosts["intel"]["start"]["platform"], "Expected x86-64")
    expressions, redux, indexes = patterns(rows, False)
    for q in cases.values():
        q["pattern"] = indexes[q["pattern"]]
        del q["text"]
    dest.mkdir(parents=True, exist_ok=True)
    for arch, results in data.items():
        summarize(dest, arch, results, cases)
    obj = dict(hosts=hosts, cases=cases, data=data, expressions=expressions,
               engines=list(ENGINES), rev=REV, redux=redux)
    html = (HERE / "blocked.html").read_text().replace("{{THEME}}", Path("tools/theme.css").read_text())
    (dest / "results.html").write_text(html.replace("{{DATA}}", js(obj)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arm", type=Path, help="ARM64 result directory")
    parser.add_argument("intel", type=Path, help="x86-64 result directory")
    parser.add_argument("output", type=Path)
    parser.add_argument("--manifest", type=Path, default=OUT / "cases.csv")
    args = parser.parse_args()
    report(args.arm, args.intel, args.output, args.manifest)

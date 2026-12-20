"""Test scheduling, worker isolation and failure handling on synthetic inputs."""

import csv
import io
import sys
import tempfile
from collections import Counter
from pathlib import Path
from unittest.mock import patch

import blocked
from blocked_report import read_cell, score
from full import ENGINES, OUT, ROUNDS


def check_schedule():
    cases = {str(i): {"model": "count"} for i in range(309)}
    cases["redux"] = {"model": "regex-redux"}
    plan = blocked.schedule(cases, ENGINES)
    assert plan == blocked.schedule(cases, ENGINES)
    assert len(plan) == 621
    for name in cases:
        indices = [i for i, row in enumerate(plan) if row["name"] == name]
        assert indices == list(range(min(indices), max(indices) + 1))
        assert {plan[i]["phase"] for i in indices} == (
            {"build", "search", "pipeline"} if name == "redux" else {"build", "search"})
    for block in plan:
        rows = block["rounds"]
        assert len(set(map(tuple, rows))) == len(rows) == ROUNDS == 7
        assert all(set(row) == set(ENGINES) for row in [block["setup"], *rows])
        assert all(sorted(Counter(col).values()) == [1, 2, 2, 2] for col in zip(*rows))
        pairs = Counter(pair for row in rows[:4] for pair in zip(row, row[1:]))
        assert len(pairs) == 12


def check_workers(root):
    (root / "compare").symlink_to((OUT / "compare").resolve())
    inputs = root / "inputs"
    inputs.mkdir()
    (inputs / "pattern").write_text("a+")
    (inputs / "text").write_text("aa xx a")
    case = dict(name="synthetic", model="count", pattern="pattern", text="text",
                unicode="0", fold="0", **dict.fromkeys(ENGINES, "2"))
    plan = blocked.schedule({"synthetic": case}, ENGINES)
    for block in plan:
        buf = io.StringIO()
        result = blocked.measure(root, case, block, blocked.Host(), csv.writer(buf))
        assert all(row[:2] == ["ok", ""] and len(row) == 9 and min(map(float, row[2:])) > 0
                   for row in result.values())
        rows = list(csv.DictReader(io.StringIO(buf.getvalue()), fieldnames=blocked.FIELDS))
        assert len(rows) == (ROUNDS + 1) * 4
        for i, order in enumerate([block["setup"], *block["rounds"]]):
            section = rows[4*i:4*i+4]
            assert [r["engine"] for r in section] == order
            assert all(int(r["round"]) == i and bool(r["ns"]) == bool(i) for r in section)
    # A validation failure disqualifies only that cell. No retry and no partial score.
    case["rust"] = "3"
    buf = io.StringIO()
    result = blocked.measure(root, case, plan[0], blocked.Host(), csv.writer(buf))
    assert result["rust"][0] == "mismatch" and not any(result["rust"][2:])
    assert all(result[e][0] == "ok" for e in ENGINES if e != "rust")
    assert sum(row[4] == "rust" for row in csv.reader(io.StringIO(buf.getvalue()))) == 1
    (inputs / "pattern").write_text("(")
    result = blocked.measure(root, case, plan[1], blocked.Host())
    assert all(row[0] == "rejected" for row in result.values())


def check_timeout():
    w = blocked.Worker([sys.executable, "-c", "import time; time.sleep(5)"])
    try:
        with patch.object(blocked, "TIMEOUT", 0.05):
            w.request()
        assert w.status == "timeout" and not w.samples and w.proc.poll() is not None
    finally:
        w.close()


def check_trace():
    """A partial cell must stay unranked, even if its first sample was fast."""
    case = dict(model="count", **dict.fromkeys(ENGINES, "2"))
    block = blocked.schedule({"x": case}, ENGINES)[0]
    events, values = [], {e: dict(status="ok", detail="") for e in ENGINES}
    for r, order in enumerate([block["setup"], *block["rounds"]]):
        for slot, e in enumerate(order, 1):
            row = values[e]
            if row["status"] != "ok":
                continue
            if r == 3 and e == "rust":
                row.update(status="timeout", detail="Test timeout")
            ns = "" if not r or row["status"] != "ok" else ("1" if e == "rust" else "42")
            events.append(dict(name="x", phase=block["phase"], round=str(r), slot=str(slot),
                               engine=e, status=row["status"], loops="1", ns=ns, before_khz=""))
            row[f"ns{r}"] = ns
    cells = read_cell(iter(events), block, values)
    assert cells[1]["status"] == "timeout" and len(cells[1]["s"]) == 2
    for c in cells:
        if c["status"] == "ok":
            c["t"] = 42
    assert score({"cells": cells}, case)["result"] == "tie"
    cells[0]["t"] = 21
    assert score({"cells": cells}, case)["result"] == "win"
    cells[0]["t"] = 84
    assert score({"cells": cells}, case)["result"] == "loss"
    timeout = cells[1]
    field = [cells[0], timeout, timeout, timeout]
    assert score({"cells": field}, case) == {"result": "win", "timeout_win": True}
    field[-1] = {"status": "rejected"}
    assert score({"cells": field}, case)["result"] == "unopposed"
    assert score({"cells": [timeout] * 4}, case)["result"] == "failed"
    events[-1]["ns"] = "43"
    try:
        read_cell(iter(events), block, values)
    except ValueError as exc:
        assert "disagree" in str(exc)
    else:
        raise AssertionError("A changed sample passed the audit")


if __name__ == "__main__":
    check_schedule()
    check_timeout()
    check_trace()
    with tempfile.TemporaryDirectory() as folder:
        check_workers(Path(folder))
    print("Checked 621 block schedules, seven turns, validation, rejections and timeouts.")

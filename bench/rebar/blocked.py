"""Run one workload at a time, alternating isolated engines at sample boundaries."""

import hashlib
import json
import math
import os
import platform
import random
import select
import subprocess
import tempfile
import time
from contextlib import ExitStack
from datetime import datetime, timezone
from pathlib import Path

SEED = 20261220
ROUNDS = 7
TIMEOUT = 10
COOLDOWN = 0.2


def schedule(cases, engines):
    """Randomized Williams squares. Every engine occupies each slot once or twice."""
    rng = random.Random(SEED)
    names = list(cases)
    rng.shuffle(names)
    plan = []
    for name in names:
        phases = ["build", "search"]
        rng.shuffle(phases)
        if cases[name]["model"] == "regex-redux":
            phases.append("pipeline")  # Upstream composite, outside both rankings.
        for phase in phases:
            orders = []
            while len(orders) < ROUNDS:
                labels = rng.sample(list(engines), 4)
                square = [[labels[(i + j) % 4] for j in (0, 1, 3, 2)]
                          for i in rng.sample(range(4), 4)]
                if not any(row in orders for row in square):
                    orders.extend(square)
            plan.append(dict(name=name, phase=phase, setup=rng.sample(list(engines), 4),
                             rounds=orders[:ROUNDS]))
    return plan


def read(path):
    try:
        return path.read_text().strip()
    except OSError:
        return ""


class Host:
    """Read the pinned CPU outside the timed section. Never gate a trial on a reading."""

    def __init__(self):
        self.affinity = sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else []
        self.cpu = None
        self.temperature = None
        if len(self.affinity) == 1:
            self.cpu = Path("/sys/devices/system/cpu") / f"cpu{self.affinity[0]}"
            core = read(self.cpu / "topology/core_id")
            for hw in Path("/sys/class/hwmon").glob("hwmon*"):
                if read(hw / "name") == "coretemp":
                    for item in hw.glob("temp*_label"):
                        if read(item) == f"Core {core}":
                            self.temperature = hw / item.name.replace("_label", "_input")

    def sample(self):
        if self.cpu is None:
            return ["", "", ""]
        return [read(self.cpu / "cpufreq/scaling_cur_freq"),
                read(self.temperature) if self.temperature else "",
                read(self.cpu / "thermal_throttle/core_throttle_count")]

    def info(self):
        info = dict(time=datetime.now(timezone.utc).isoformat(), affinity=self.affinity,
                    load=os.getloadavg(), platform=platform.platform(),
                    python=platform.python_version())
        if self.cpu is not None:
            for field in ("scaling_driver", "scaling_governor", "scaling_min_freq",
                          "scaling_max_freq", "base_frequency"):
                info[field] = read(self.cpu / "cpufreq" / field)
            info["no_turbo"] = read(self.cpu.parent / "intel_pstate/no_turbo")
            info["siblings"] = read(self.cpu / "topology/thread_siblings_list")
            info["core"] = self.sample()
        return info


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def manifest(root, plan, host):
    sha = hashlib.sha256()
    for path in sorted(Path("include").rglob("*.hh")):
        sha.update(str(path.relative_to("include")).encode() + b"\0" + bytes.fromhex(digest(path)))
    src = Path(__file__).parent
    return dict(start=host.info(), seed=SEED, rounds=ROUNDS, timeout_s=TIMEOUT,
                cooldown_s=COOLDOWN, inputs=digest(root / "cases.csv"),
                binary=digest(root / "compare"), headers=sha.hexdigest(),
                sources={name: digest(src / name) for name in
                         ("full.cc", "lines.hh", "full.py", "blocked.py")},
                schedule=hashlib.sha256(json.dumps(plan, sort_keys=True).encode()).hexdigest())


class Worker:
    """Only time spent preparing or serving requests consumes the engine's budget."""

    def __init__(self, cmd):
        self.cmd = cmd
        self.proc = None
        self.error = tempfile.TemporaryFile()
        self.samples = []
        self.loops = 0
        self.elapsed = 0
        self.status = "ok"
        self.detail = ""

    def close(self):
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.kill()
            self.proc.wait()
            self.proc.stdin.close()
            self.proc.stdout.close()
        self.error.close()

    def request(self):
        start = time.monotonic()
        deadline = start + TIMEOUT - self.elapsed
        try:
            if self.proc is None:
                self.proc = subprocess.Popen(self.cmd, stdin=subprocess.PIPE,
                                             stdout=subprocess.PIPE, stderr=self.error)
            else:
                self.proc.stdin.write(b"+")
                self.proc.stdin.flush()
            pipe = self.proc.stdout
            if not select.select([pipe], [], [], max(0, deadline - time.monotonic()))[0]:
                raise TimeoutError
            line = pipe.readline()
            if not line or len(self.samples) + 1 == ROUNDS:
                code = self.proc.wait(timeout=max(0, deadline - time.monotonic()))
                if code:
                    self.status = {2: "rejected", 3: "mismatch", 4: "limit"}.get(code, "error")
                    self.error.seek(0)
                    err = self.error.read().decode(errors="replace").strip().splitlines()
                    self.detail = err[-1][:180] if err else f"exit {code}"
                    return
                if not line:
                    raise RuntimeError("Missing response from benchmark worker")
            if not self.loops:
                tag, loops = line.split()
                self.loops = int(loops)
                if tag != b"ready" or self.loops < 1:
                    raise RuntimeError("Expected blocked benchmark handshake")
            else:
                ns = float(line)
                if not math.isfinite(ns) or ns <= 0:
                    raise RuntimeError("Invalid timing sample")
                self.samples.append(line.decode().strip())
        except (TimeoutError, subprocess.TimeoutExpired):
            self.status = "timeout"
            self.detail = f"{TIMEOUT} s active budget, including setup and validation"
            self.proc.kill()
            self.proc.wait()
        finally:
            self.elapsed += time.monotonic() - start


FIELDS = ["name", "phase", "round", "slot", "engine", "status", "loops", "ns",
          "start_unix_ns", "active_ns", "before_khz", "before_mc", "before_throttles",
          "after_khz", "after_mc", "after_throttles"]


def measure(root, case, block, host, log=None):
    phase = block["phase"]
    model = case["model"] if phase == "pipeline" else phase + ":" + case["model"]
    with ExitStack() as stack:
        workers = {}
        for e in block["setup"]:
            args = [root / "compare", e, model, case["unicode"], case["fold"],
                    root / "inputs" / case["pattern"], root / "inputs" / case["text"],
                    case[e], str(ROUNDS), "--blocked"]
            workers[e] = Worker(args)
            stack.callback(workers[e].close)
        time.sleep(COOLDOWN)
        for r, order in enumerate([block["setup"], *block["rounds"]]):
            for slot, e in enumerate(order, 1):
                w = workers[e]
                if w.status != "ok":
                    continue
                before = host.sample()
                start, elapsed = time.time_ns(), w.elapsed
                w.request()
                after = host.sample()
                if log is not None:
                    sample = w.samples[-1] if r and w.status == "ok" else ""
                    log.writerow([case["name"], phase, r, slot, e, w.status, w.loops, sample,
                                  start, round((w.elapsed - elapsed) * 1e9), *before, *after])
        results = {}
        for e, w in workers.items():
            if w.status == "ok" and len(w.samples) != ROUNDS:
                raise RuntimeError(f"Incomplete cell for {case['name']} {phase} {e}")
            results[e] = [w.status, w.detail, *(w.samples if w.status == "ok" else [""] * ROUNDS)]
        return results

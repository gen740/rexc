"""Run a single isolated process per cell. Keep non-timing outcomes explicit."""
import argparse
import csv
from pathlib import Path
import random
import resource
import signal
import subprocess
import sys

LENGTHS = (16, 24, 32, 64, 256, 1024, 4096, 16384, 65536)
ENGINES = ("rexc static", "rexc dynamic", "Rust regex", "RE2", "PCRE2-JIT", "CTRE", "std::regex")
FIELDS = ("family", "case", "pattern", "groups", "input", "n", "engine", "status", "median_ns",
          "visits", "copies", "bytes_copied", "lazy_steps", "transitions", "fallback", "fallback_at", "resume_at")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--baseline", action="store_true")
    args = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    patterns = list(csv.reader(subprocess.check_output([args.binary, "list"], text=True).splitlines()))
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(FIELDS)
    jobs = [(p, outcome) for p in patterns for outcome in ("hit", "miss")]
    rng = random.Random(740)
    stopped = set()
    for n in LENGTHS:
        rng.shuffle(jobs)
        for case, outcome in jobs:
            key = case[1]
            params = [key, str(n), outcome]
            oracle = subprocess.check_output([args.binary, "oracle", *params], text=True, timeout=2).strip()
            engines = list(ENGINES[:2]) if args.baseline else list(ENGINES)
            rng.shuffle(engines)
            for engine in engines:
                series = (key, outcome, engine)
                status, median, counters = "skipped", "", [""] * 8
                if series not in stopped:
                    try:
                        r = subprocess.run([args.binary, engine, *params], capture_output=True,
                                           timeout=1, text=True)
                        if r.returncode < 0:
                            status = signal.Signals(-r.returncode).name
                        else:
                            if r.returncode:
                                raise RuntimeError((series, n, r.returncode, r.stderr))
                            status, *data = r.stdout.strip().split(",")
                            if status == "ok":
                                digest, median = data
                                if digest != oracle:
                                    status = "groups"
                                assert float(median) > 0
                            elif status not in ("mismatch", "limit"):
                                raise RuntimeError((series, n, status))
                    except subprocess.TimeoutExpired:
                        status = "timeout"
                    if engine.startswith("rexc") and status != "ok":
                        raise RuntimeError((series, n, status))
                    if status not in ("ok", "groups", "mismatch"):
                        stopped.add(series)
                    if engine.startswith("rexc"):
                        trace = subprocess.check_output([args.trace, engine, *params], text=True, timeout=2)
                        counters = list(map(int, trace.strip().split(",")))
                        assert len(counters) == 8
                writer.writerow([*case, outcome, n, engine, status, median, *counters])
        sys.stdout.flush()
        print(f"n={n} complete", file=sys.stderr)


if __name__ == "__main__":
    main()

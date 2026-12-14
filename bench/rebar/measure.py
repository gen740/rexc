"""Measure the same shuffled engine/case pairs on each host."""

import csv
import random
import subprocess
import sys
from pathlib import Path

root = Path("build/external")
with (root / "cases.csv").open() as f:
    cases = list(csv.DictReader(f))
rng = random.Random(20261214)
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["round", "name", "engine", "elapsed_ns", "loops", "status"])
for i in range(1, 8):
    rng.shuffle(cases)
    for c in cases:
        engines = ["rexc", "rust", "re2", "pcre2"]
        if c["static"] == "1":
            engines.extend(["static", "ctre"])
        rng.shuffle(engines)
        for engine in engines:
            with (root / (c["name"] + ".klv")).open("rb") as data:
                try:
                    result = subprocess.run(
                        [root / "compare", engine, c["expected"]],
                        stdin=data,
                        capture_output=True,
                        text=True,
                        timeout=10,
                    )
                    if result.returncode:
                        raise RuntimeError((engine, c["name"], result.stderr))
                    ns, loops = map(int, result.stdout.strip().split(","))
                    assert ns > 0 and loops > 0
                    out.writerow([i, c["name"], engine, ns, loops, "ok"])
                except subprocess.TimeoutExpired:
                    out.writerow([i, c["name"], engine, "", "", "timeout"])
            sys.stdout.flush()
    print("Round", i, "complete", file=sys.stderr)

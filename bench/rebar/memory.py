"""Whole-process high-water RSS. Run separately from the timing experiment."""

import csv
import subprocess
import sys
from pathlib import Path

root = Path("build/external")
with (root / "cases.csv").open() as f:
    cases = list(csv.DictReader(f))
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["case", "engine", "trial", "peak_bytes"])
for c in cases:
    if c["name"] not in ("literal", "name-sherlock", "words", "email", "uri"):
        continue
    for engine in ["rexc", "re2", "rust", "pcre2"]:
        for trial in range(1, 4):
            with (root / (c["name"] + ".klv")).open("rb") as data:
                result = subprocess.run(
                    [root / "memory", engine, c["expected"]],
                    stdin=data,
                    capture_output=True,
                    text=True,
                    timeout=10,
                    check=True,
                )
            out.writerow([c["name"], engine, trial, int(result.stdout)])

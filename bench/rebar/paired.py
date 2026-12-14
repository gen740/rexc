"""Alternate two builds of the same rebar runner and verify every timing."""

import argparse
import csv
import random
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--inputs", type=Path, default=Path("build/external"))
    args = parser.parse_args()
    with (args.inputs / "cases.csv").open() as f:
        workloads = [
            (row["name"], engine, row["expected"])
            for row in csv.DictReader(f)
            for engine in (["rexc", "static"] if row["static"] == "1" else ["rexc"])
        ]
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(["round", "name", "engine", "before_ns", "after_ns"])
    rng = random.Random(20261214)
    for i in range(8):
        rng.shuffle(workloads)
        for name, engine, expected in workloads:
            times = [0, 0]
            for j in (i % 2, 1 - i % 2):
                binary = [args.before, args.after][j]
                with (args.inputs / (name + ".klv")).open("rb") as data:
                    result = subprocess.check_output(
                        [binary.resolve(), engine, expected], stdin=data, timeout=10
                    )
                ns, loops = map(int, result.split(b","))
                if min(ns, loops) <= 0:
                    raise ValueError(f"Invalid measurement for {name} in {binary}")
                times[j] = ns / loops
            out.writerow([i + 1, name, engine, *times])
        sys.stdout.flush()


if __name__ == "__main__":
    main()

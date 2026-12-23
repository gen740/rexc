"""Measure the cost of parsing each public entry point in an empty C++20 TU."""

import argparse
from pathlib import Path
import random
import statistics
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--rounds", type=int, default=5)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")

    root = Path(__file__).resolve().parent.parent
    headers = (
        "static", "dynamic", "rexc", "bytes_static", "bytes_dynamic", "bytes"
    )
    results = {name: [] for name in headers}
    order = list(headers)
    rng = random.Random(740)
    with tempfile.TemporaryDirectory(prefix="rexc-headers-") as temp:
        source = Path(temp) / "include.cc"
        for _ in range(args.rounds):
            rng.shuffle(order)
            for name in order:
                source.write_text(f"#include <rexc/{name}.hh>\nint main() {{ return 0; }}\n")
                start = time.perf_counter_ns()
                subprocess.run(
                    [args.cxx, "-std=c++20", "-O0", "-fsyntax-only", "-I", str(root / "include"), str(source)],
                    check=True,
                )
                results[name].append((time.perf_counter_ns() - start) / 1_000_000)
    print("Header,median milliseconds")
    for name in headers:
        print(f"rexc/{name}.hh,{statistics.median(results[name]):.1f}")


if __name__ == "__main__":
    main()

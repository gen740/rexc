"""Measure retained malloc bytes in a fresh macOS process per engine and input."""
import csv
import subprocess
import sys

from full import ENGINES, MEASUREMENT_TIMEOUT, OUT, verified_cases

SCANS = 3
SIZES = ("prepared_bytes", "retained_bytes", "jit_code_bytes")
FAILURES = {2: "rejected", 3: "mismatch", 4: "limit"}


def single_cases(cases):
    return {name: c for name, c in cases.items()
            if c["patterns"] == "1" and c["model"] != "regex-redux"}


def measure(case, engine):
    inputs = OUT / "inputs"
    cmd = [OUT / "heap", engine, case["model"], case["unicode"], case["fold"],
           inputs / case["pattern"], inputs / case["text"], case[engine], str(SCANS)]
    try:
        p = subprocess.run(cmd, text=True, capture_output=True, errors="replace",
                           timeout=MEASUREMENT_TIMEOUT)
    except subprocess.TimeoutExpired:
        return ["timeout", "", "", ""]
    if p.returncode in FAILURES:
        return [FAILURES[p.returncode], "", "", ""]
    if p.returncode:
        sys.exit(f"{case['name']} {engine} failed ({p.returncode}) {p.stderr.strip()}")
    prepared, retained, code = map(int, p.stdout.split(","))
    return ["ok", prepared, retained, code]


def run():
    cases = single_cases(verified_cases())
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["name", "engine", "pattern", "text", "expected", "scans",
                     "status", *SIZES])
    for i, (name, case) in enumerate(cases.items(), 1):
        for engine in ENGINES:
            writer.writerow([name, engine, case["pattern"], case["text"], case[engine],
                             SCANS, *measure(case, engine)])
        if i % 25 == 0 or i == len(cases):
            print(f"{i}/{len(cases)} {name}", file=sys.stderr, flush=True)


if __name__ == "__main__":
    run()

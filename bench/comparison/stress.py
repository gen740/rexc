"""Run individual full-match cases in bounded, isolated child processes."""
import csv
from pathlib import Path
import subprocess
import sys

binary = Path(sys.argv[1]).resolve()
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(("engine", "length", "status", "median_ns"))
for name in ("rexc static","rexc dynamic","CTRE","PCRE2-JIT","RE2","Vectorscan","Rust regex","std::regex"):
    stopped = False
    for n in (16, 24, 32, 64, 256, 1024, 4096, 16384, 65536):
        value, status = "", "skipped" if stopped else "ok"
        if not stopped:
            try:
                run = subprocess.run([str(binary),name,str(n)],capture_output=True,text=True,timeout=1)
                if run.returncode:
                    raise RuntimeError((name,n,run.returncode,run.stderr))
                if run.stdout.strip()=="limit":
                    status="limit"
                else:
                    value=float(run.stdout)
                    assert value > 0
            except subprocess.TimeoutExpired:
                status="timeout"
            stopped=status!="ok"
        writer.writerow((name,n,status,value))

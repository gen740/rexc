"""Count NFA operations in a private untimed build of the dynamic KLV runner."""

import csv
import os
import shutil
import subprocess
import sys
from pathlib import Path

root = Path("build/external")
trace = root / "trace"
shutil.copytree("include/rexc", trace / "rexc", dirs_exist_ok=True)
header = trace / "rexc/detail/run.hh"
src = header.read_text()
for needle, insert in [
    ("namespace rexc::detail {", "inline size_t visits=0, copies=0, bytes=0;"),
    ("constexpr bool visit(int pc, size_t* regs) {", "++visits;"),
    ("std::copy_n(regs, stride,", "++copies; bytes += stride * sizeof(size_t);"),
]:
    assert src.count(needle) == 1
    if needle.startswith("std::"):
        src = src.replace(needle, insert + needle)
    else:
        src = src.replace(needle, needle + insert)
header.write_text(src)
src = Path("bench/rebar/runner.cc").read_text()
a = src.index("  measure([&] { return run_rexc(*re,")
b = src.index("} catch", a)
src = (
    src[:a]
    + """
  auto value=run_rexc(*re,model,text);
  using namespace rexc::detail;
  cout << value << ',' << visits << ',' << copies << ',' << bytes << '\\n';
"""
    + src[b:]
)
(trace / "count.cc").write_text(src)
subprocess.run(
    [
        os.environ.get("CXX", "clang++"),
        "-O2",
        "-std=c++20",
        "-I" + str(trace),
        trace / "count.cc",
        "-o",
        trace / "count",
    ],
    check=True,
)
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["case", "visits", "copies", "logical_bytes"])
with (root / "cases.csv").open() as handle:
    for row in csv.DictReader(handle):
        with (root / (row["name"] + ".klv")).open("rb") as data:
            result = subprocess.check_output([trace / "count"], stdin=data, text=True)
        value, visits, copies, size = map(int, result.split(","))
        assert value == int(row["expected"])
        out.writerow([row["name"], visits, copies, size])

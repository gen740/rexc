"""Build and validate both static engines on every full-suite workload."""
import argparse
import csv
import hashlib
import os
import platform
import random
import re
import resource
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from full import MEASUREMENT_TIMEOUT

root = Path("build/full")
out = root / "templates"
inputs = root / "inputs"
arch = "-mcpu=native" if platform.machine() in ("arm64", "aarch64") else "-march=native"
cxx = [os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-DNDEBUG",
       arch, "-Iinclude", "-Ibench/rebar"]
for prefix in Path("build/comparison/paths").read_text().splitlines():
    if (Path(prefix) / "include/ctre.hpp").exists():
        cxx.extend(["-isystem", prefix + "/include"])
        break
else:
    raise SystemExit("CTRE missing from build/comparison/paths")


def unit(c, engine):
    raw = b"(?i)" * int(c["fold"]) + (inputs / c["pattern"]).read_bytes()
    pat = '"' + "".join(chr(x) if 32 <= x < 127 and x not in (34, 92)
                        else f"\\{x:03o}" for x in raw) + '"'
    if engine == "ctre" and c["unicode"] == "1":
        pat = "u8" + pat
    # CTRE singleline makes dot consume a newline. Its multiline option
    # also changes anchors, so only switch for unanchored expressions.
    multiline = b"." in raw and b"^" not in raw and b"$" not in raw and b"(?s" not in raw
    head = f"""#define CTRE_ENGINE {int(engine == "ctre")}
#define SCALARS {c["unicode"]}
#define MULTILINE {int(multiline)}
"""
    model = c["model"]
    if model == "regex-redux":
        return head + '#include "static_redux.hh"\n'
    caps = "true" if model.endswith("captures") else "false"
    add = "m.size()" if model == "count-spans" else "groups"
    stop = "true" if model == "grep" else "false"
    loop = "  scan(text);"
    if model.startswith("grep"):
        loop = """  while (!text.empty()) {
    auto end = text.find('\\n');
    auto line = text.substr(0, end);
    if (end != View::npos && line.ends_with('\\r')) line.remove_suffix(1);
    scan(line);
    if (end == View::npos) break;
    text.remove_prefix(end + 1);
  }"""
    return head + f"""#include "static_search.hh"
size_t search(View text) {{
  size_t n = 0;
  auto scan = [&](View subject) {{
    each<{pat}, {caps}>(subject, [&](View m, size_t groups) {{
      n += {add};
      return {stop};
    }});
  }};
{loop}
  return n;
}}
"""


def cpu():
    # Each worker waits for just one compiler process tree at a time.
    stats = resource.getrusage(resource.RUSAGE_CHILDREN)
    return stats.ru_utime + stats.ru_stime


def memory_limit(log):
    with log.open("rb") as stream:
        return any(line.startswith(b"virtual memory exhausted") or
                   b"fatal error: Killed" in line for line in stream)


def rejection_reason(log):
    """Keep a short diagnostic without publishing source dumps or local paths."""
    if not log.is_file():
        return ""
    text = log.read_text(errors="replace")
    if "constexpr evaluation hit maximum step limit" in text or "operation count exceeds limit" in text:
        return "Constexpr evaluation limit"
    if "constexpr loop iteration count exceeds limit" in text:
        return "Constexpr loop limit"
    if "constexpr evaluation depth exceeds" in text or "constexpr evaluation exceeded maximum depth" in text:
        return "Constexpr depth limit"
    if "exceeded expression nesting limit" in text:
        return "Expression nesting limit"
    if "template instantiation depth exceeds" in text or "exceeded maximum depth of" in text:
        return "Template depth limit"
    syntax = re.search(r"ctre::problem_at_position<([0-9]+)>", text)
    if syntax:
        return f"CTRE syntax error at {syntax[1]}"
    if "static Unicode scratch exceeds" in text:
        return "Static capture storage limit"
    for reason in ("expanded program too large", "expansion limit exceeded",
                   "too many captures", "static capture scratch limit exceeded",
                   "too many static character sets", "repetition too large"):
        if reason in text:
            return reason.capitalize()
    if "invalid explicitly-specified argument" in text:
        return "Invalid template argument"
    return ""


def build(key):
    obj = out / (key + ".o")
    log = out / (key + ".log")
    with log.open("wb") as err:
        try:
            start = cpu()
            p = subprocess.run([*cxx, "-c", out / (key + ".cc"), "-o", obj],
                               stderr=err, timeout=60)
            ns = round((cpu() - start) * 1e9)
            if p.returncode:
                if p.returncode < 0 or memory_limit(log):
                    return "", "limit"
                return "", "rejected"
            p = subprocess.run([*cxx, obj, out / "driver.o", "-o", out / key],
                               stderr=err, timeout=30)
            return ns, "ok" if not p.returncode else "link error"
        except subprocess.TimeoutExpired:
            return "", "build timeout"


def run(c, key, status):
    if status == "build timeout" and memory_limit(out / (key + ".log")):
        return status, "Build timed out. The compiler also reported memory exhaustion.", []
    if status == "rejected":
        return status, rejection_reason(out / (key + ".log")), []
    if status != "ok":
        return status, "", []
    try:
        p = subprocess.run([out / key, inputs / c["text"], c["rexc"]],
                           capture_output=True, timeout=MEASUREMENT_TIMEOUT)
    except subprocess.TimeoutExpired:
        return "timeout", f"{MEASUREMENT_TIMEOUT} s including validation and samples", []
    if p.returncode == 3:
        return "mismatch", p.stderr.decode(errors="replace").strip(), []
    if p.returncode:
        return "error", f"process exit {p.returncode}", []
    samples = p.stdout.decode().split()
    assert len(samples) == 7 and all(float(t) > 0 for t in samples)
    return "ok", "", samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("static", "ctre"),
                        help="Build and measure only the specified engine")
    engine = parser.parse_args().engine
    out.mkdir(exist_ok=True)
    with (root / "cases.csv").open() as f:
        cases = list(csv.DictReader(f))
    assert len(cases) == 310
    for key in {c[k] for c in cases for k in ("pattern", "text")}:
        assert hashlib.sha256((inputs / key).read_bytes()).hexdigest() == key
    rng = random.Random(20261215)
    pairs = [(c, e) for c in cases for e in ("static", "ctre")]
    rng.shuffle(pairs)
    if engine:
        pairs = [pair for pair in pairs if pair[1] == engine]
    jobs = []
    unique = {}
    for c, engine in pairs:
        src = unit(c, engine).encode()
        key = engine + "-" + hashlib.sha256(src).hexdigest()
        if key not in unique:
            (out / (key + ".cc")).write_bytes(src)
            unique[key] = None
        jobs.append((c, engine, key))
    subprocess.run([*cxx, "-c", "bench/rebar/static_driver.cc", "-o", out / "driver.o"],
                   check=True)
    print("Distinct translation units", len(unique), file=sys.stderr)
    with ProcessPoolExecutor(max_workers=int(os.environ.get("JOBS", "4"))) as pool:
        for i, (key, result) in enumerate(zip(unique, pool.map(build, unique)), 1):
            unique[key] = result
            if i % 50 == 0:
                print("Built", i, file=sys.stderr)
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["name", "engine", "unit", "build_ns", "status", "detail",
                     *[f"ns{i+1}" for i in range(7)]])
    for c, engine, key in jobs:
        cost, status = unique[key]
        status, detail, samples = run(c, key, status)
        writer.writerow([c["name"], engine, key, cost, status, detail, *(samples or [""] * 7)])
        sys.stdout.flush()


if __name__ == "__main__":
    main()

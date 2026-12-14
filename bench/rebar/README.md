# External regex workloads

The [manifest](../../docs/benchmarks/external-cases.csv) lists 50 byte-mode
definitions from [rebar at 463d00f](https://github.com/BurntSushi/rebar/tree/463d00f31887e84c38467805b9e3122c314b9521/benchmarks/definitions).
The patterns, haystacks and aggregate expectations come from upstream.
This project selects the subset and supplies the C++ adapters and timing loop.
The comparisons are local runs. They are independent of upstream scores.

## Run from the repository root

Use Python 3.11+, Git, Nix and a C++20 compiler. On Linux set `CXX=g++`.
The comparison uses the same pinned dependencies as the microbenchmarks.
The checkout, generated inputs and executables stay under `build/`.

```sh
export CXX=clang++
python3 bench/rebar/suite.py
mkdir -p build/comparison
nix build --impure --no-link --print-out-paths -f bench/comparison/deps.nix > build/comparison/paths
bash bench/rebar/build.sh
python3 bench/rebar/measure.py > build/external/results.csv
bash bench/rebar/build.sh memory
python3 bench/rebar/memory.py > build/external/memory.csv
python3 bench/rebar/trace.py > build/external/trace.csv
```

To publish a fresh run, copy results to `docs/benchmarks/external.csv` and
memory to `docs/benchmarks/memory.csv`. Prefix both names with `x86-` for
the Intel run. Keep one copy of `cases.csv` as `external-cases.csv` and one
of `trace.csv` as `trace.csv`. The trace counts depend on the algorithm
and word size. The report uses the 64-bit ARM trace for both hosts.
Retain the historical `external-before.csv`, `pre-lazy.csv`, `pre-pair.csv` and
`pre-scan.csv` files for each host. Rebuild the report with `python3 -B bench/comparison/report.py`.

The report generator also renders the frozen `v0.1.0.html` comparison
from the `v0.1.0-*.csv` snapshots. Both versions use the same manifest.
Keep the release inputs and `pre-padding-*.csv` cost snapshots unchanged
when publishing a new optimized run. Update the measured revision in
`bench/comparison/report.py` along with the current data. The assembly
page also compares all Rebar and microbenchmarks with the
`41a4425-*.csv` and `x86-41a4425-*.csv` snapshots. These are separate
seven-round Rebar and nine-round microbenchmark runs on the same hosts.
The ARM64 baseline used cb373d8, immediately before an AVX2-only change.
Keep `41a4425-trace.csv` for comparison with the bounded prefix scan.

## Paired regression check

Build the same benchmark adapter against each version of the headers with
the same compiler and flags. Save the baseline executable as
`build/external/ref41` before building the current executable. Run this
separately from the comparison suite to avoid contention.

```sh
python3 bench/rebar/paired.py build/external/ref41 build/external/compare > build/paired.csv
```

Each of eight rounds shuffles the 67 dynamic and static workloads and times
the two binaries consecutively on each input. Their order alternates by round.
The runner checks the expected count before and during timing. The report
shows the median of the eight paired ratios alongside the number of slower
pairs. The 5% flag is a review aid. It does not establish statistical
significance. Copy these files to `docs/benchmarks/paired.csv` and
`docs/benchmarks/x86-paired.csv` when publishing.

## Standalone runner

The default build of [runner.cc](runner.cc) needs only rexc. It accepts the
[rebar KLV format](https://github.com/BurntSushi/rebar/blob/463d00f31887e84c38467805b9e3122c314b9521/KLV.md)
on stdin and emits nanoseconds and counts on stdout. This mode observes the
supplied warm-up and iteration limits. It supports one byte-mode pattern,
ASCII case folding, count, count-spans and grep. It rejects unsupported
models, multiple patterns and Unicode mode. It uses rexc's empty-match
iteration rules. All comparison patterns have non-empty matches.

```sh
clang++ -std=c++20 -O3 -Iinclude bench/rebar/runner.cc -o build/rexc-klv
python3 tests/klv.py build/rexc-klv
build/rexc-klv < build/external/name-whitespace.klv
```

## Coverage and interpretation

- Sherlock and Leipzig vary literal frequency, case folding, classes,
  alternation and bounded repetitions. RSC varies anchors, long needles and
  input sizes. Mariomka supplies email, URI and IPv4 patterns. Two simplified
  Cloudflare cases and a source-code grep complete the suite.
- The selection in [suite.py](suite.py) is explicit. It emphasizes supported
  byte syntax. The selection excludes word boundaries and lazy quantifiers,
  which rexc now supports, as well as unsupported Unicode properties. Related variants have equal
  weight. The 17 precompiled cases use identical syntax for CTRE and rexc.
  The Mariomka email character class failed to compile with CTRE 3.11.0 and
  remains in the dynamic group only. No static cases contribute to the
  dynamic score. Vectorscan and std::regex remain in the microbenchmarks.
- Every measured process checks the upstream aggregate, then times whole
  passes in batches of 1, 2, 4 and so on. The first batch lasting at least
  5 ms supplies the sample. Aggregate equality is weaker than checking
  every matched offset. The original microbenchmarks check individual
  outputs. An engine error aborts the run. A ten-second process timeout
  is recorded and prevents publication of an incomplete ranking.
- Seven rounds shuffle workloads and engines with seed 20261214. Compilation,
  setup, process startup and I/O are outside the timer. Runs reuse input
  buffers and compiled expressions. The engine APIs have different overheads.
  Compare medians within each machine. The two hosts also differ in OS,
  compiler, allocator and standard library.
- The separate memory build reports peak process RSS after validation via
  macOS getrusage or Linux VmHWM. It includes the common binary, runtime,
  data and code pages. The untimed [trace](trace.py) instruments a private
  header copy and checks every aggregate again. The trace counts lazy DFA attempts, completed searches, byte steps and
  transitions built across all calls. Timing builds contain no counters.

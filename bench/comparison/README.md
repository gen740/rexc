# Reproduce the microbenchmarks

The [external suite](../rebar/README.md) has its own runner and input files.
The report combines both suites.

Run from the repository root with Nix, Python 3 and a C++20 compiler.
The [dependency set](deps.nix) uses the same nixpkgs snapshot as HOSQ.
The core library has no dependency on the comparison engines.

```sh
CXX=clang++ bench/comparison/run.sh  # Apple M3 Max
CXX=g++ bench/comparison/run.sh      # Intel Core i9-9880H on Linux
```

Run one command on each host. Collect `results.csv`, `cost.csv` and
`stress.csv` from `build/comparison/`. To publish a new comparison, place
the ARM files in `docs/benchmarks/` and add the Intel files with an `x86-`
prefix. Review the machine descriptions and observations in `report.html`.
Run `python3 bench/comparison/report.py` to validate the samples and
regenerate the standalone HTML. The checked-in report expects native JIT
on both hosts. The historical ARM snapshots are separate measurements.

## Protocol

- The [harness](main.cc) generates eleven ASCII workloads with MT19937
  seed 20261214. Shuffle order can differ across standard libraries.
  Half the inputs match. Each engine must produce the expected result for
  every record before timing begins.
- Date and identifier validation require full matches. Date extraction
  consumes all eight digits. The access log case hashes the client address,
  method and path. URL and email cases return the first span among malformed
  candidates. Vectorscan runs only the Boolean cases in this harness.
- Error and alert searches use lowercase filler and hits at the end.
  The noisy case inserts 64 invalid codes per 8 KiB. The two alert cases
  compare eight literals with and without a shared colon. Vectorscan uses
  one multi-pattern database per case. Other engines use alternation.
- Single-threaded timings include the matching call and output consumption.
  Compilation, input generation, checks and scratch setup are excluded.
  Warm-up doubles the batch count until a sample reaches 12 ms. Nine rounds
  shuffle engine order with seed 1742. Results are medians of batch means.
- [Compilation](cost.cc) records first calls and warm medians separately.
  Estimated break-even uses successful full matches on one input. It depends
  on the pattern and data. Some engines defer work until matching.
- [Stress matrix](../pressure/README.md) adds 20 workloads, hits and misses,
  isolated resource failures and separate static and dynamic operation counts.
- [Original stress test](stress.py) isolate each failing full match of `(a|aa)+`
  on a run of a characters followed by an exclamation mark. The one-second
  process budget includes setup. After an engine limit or timeout, longer
  inputs are skipped. Compare scaling within this workload only.

## Inspect the generated assembly

The [assembly probes](assembly.cc) isolate static operations from the timing
harness. On the reference AArch64 host, use

```sh
mkdir -p build/comparison
clang++ -std=c++20 -O3 -mcpu=native -Iinclude -S bench/comparison/assembly.cc \
  -o build/comparison/assembly.s
```

The identifier loop uses two NEON `tbl.16b` instructions to check 16 bytes.
The fixed-width search and shared-suffix search call `memchr` through
`string_view::find`. The date predicate lowers contiguous byte ranges to
unsigned comparisons. Dynamic code is emitted at runtime by the
[AArch64 JIT](../../include/rexc/detail/jit/jit.hh).

The [matching baseline](../../docs/benchmarks/before.csv) predates the
scan and JIT optimizations. The [current run](../../docs/benchmarks/results.csv)
shares seven workloads with that baseline. The alert workload
is particularly favorable to a shared-suffix filter because its filler
never contains a colon. It does not measure arbitrary pattern sets.


## Compile latency

The [compilation harness](../compile.cc) runs independently of the comparison
libraries. Run it on an AArch64 host with the same compiler and flags as the
matching harness.

```sh
clang++ -O3 -DNDEBUG -mcpu=native -std=c++20 -Iinclude bench/local/compile.cc -o build/compile
build/compile
```

The [baseline](../../docs/benchmarks/compile-before.csv) used the previous
vector-based emitter with a code-size accessor added for measurement.
The [optimized run](../../docs/benchmarks/compile-after.csv) includes
the direct parser, stack-based branch patching and mapping reuse. The two
executables ran consecutively. Each case has 32 warm-ups and 1,001 timed calls.
The input stays constant, but every call regenerates the code. Each result
is verified and destroyed outside the timed interval. The reported allocation
count comes from the last call and excludes OS mappings. The emitted byte
count excludes page rounding and unused capacity.

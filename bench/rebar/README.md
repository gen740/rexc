# External regex workloads

## All 310 workloads

The [complete report](../../docs/benchmarks/full.html) uses every non-test
definition in the pinned tree. There are 360 definitions in total. The 50
diagnostics under `test/` are separate from the original 50-case selection.
No benchmark in this revision requires a backreference. The inventory
checks for common backreference syntax so an upstream change requires
review. Regular expressions in `opt/backtrack` stay in the comparison.

See the [benchmark guide](../README.md#full-rebar-comparison) for dependencies
and individual phases. Run from the repository root.

```sh
JOBS=4 bash bench/run.sh rebar
```

The runner prepares inputs, validates adapters and writes results to
`build/full/results/`. For a custom run, start with a new output directory.

```sh
set -e
export CXX=clang++
python3 -B bench/rebar/suite.py
python3 -B bench/rebar/full.py prepare
mkdir -p build/comparison
nix build --impure --no-link --print-out-paths -f bench/comparison/deps.nix > build/comparison/paths
bash bench/rebar/build.sh full
python3 -B bench/rebar/check_full.py
python3 -B bench/rebar/check_blocked.py
python3 -B bench/rebar/full.py run --output build/full/results
JOBS=4 python3 -B bench/rebar/static_time.py > build/full/results/static-time.csv
```

The [manifest](../../docs/benchmarks/full-cases.csv) records SHA-256 digests of
the transformed expression and input, options and each engine's expected
count. All bindings consume single expressions. For the 21 multi-pattern
definitions they use an ordered alternation of non-capturing groups. This
changes the task for native set engines, so keep those results separate.
The remaining 289 cases cover 255 searches, 33 compilations and regex-redux.
For grep, every adapter runs a boolean search on each line, excluding
LF and CRLF terminators. The full, static and KLV adapters share [one line splitter](lines.hh) and
use only public matching APIs. Private counters are collected separately
by the untimed trace script.
The timed work includes line handling. Grep with captures stays line based.

The adapter implements count, count-spans, count-captures, grep,
grep-captures, compile and regex-redux. All four engines are attempted even
where upstream publishes counts only for a subset.

All four views use the same 310 definitions. The two dynamic CSVs are
written together. `latest.csv` holds the upstream operations.
`complement.csv` adds a compile measurement
to each of the 271 search workloads and a warmed count to each of the 38
compile workloads. Every build is validated with its original operation
outside the timer. Compile-model validation texts can be very short.
The search timings for those rows only describe the supplied input.

For regex-redux the complementary pass records two rows per engine.
One times construction of all 15 expressions. The other times the complete
sequence of searches and substitutions using those precompiled expressions.
Both validate intermediate results and the final length. The combined
upstream pipeline time remains in the raw first pass only.

### Runtime results

Search and compile blocks for one case run back to back in seeded order.
After a 200 ms cooldown each block starts four isolated workers. They
warm up sequentially and take one turn each in seven shuffled rounds.
Each engine occupies each position once or twice. Failed workers leave
empty slots. There are no retries or frequency-based exclusions.

Search doubles the batch size until an untimed batch lasts at least 1 ms.
All seven samples use that repeat count. A compile turn times construction,
including eager JIT work. Validation, scratch preparation and destruction
are outside the compile timer. Each engine has 10 seconds of active wall
time per block including setup, warm-up and validation. Waiting for other
engines does not count. Only seven validated samples yield a median.

Keep `latest.csv`, `complement.csv`, `plan.json`, `run.json` and
`events.csv` together. Round zero records setup. The log includes
partial results and, on pinned Linux hosts where available, clock and
temperature readings at the edges of each turn. The harness never changes
the CPU governor or Turbo settings. `bench/run.sh` also saves compiler
and dependency information in `system.txt`.

Copy both result directories to a checkout with the same
`build/full/cases.csv`, then run the following command.

```sh
python3 -B bench/rebar/blocked_report.py path/to/arm path/to/intel build/report
```

The report checks both execution logs against the schedule and CSVs.
Open `build/report/results.html` to inspect the seven rounds. A validated rexc
result wins when its median beats every valid peer or all three peers
time out. Timeout wins contribute no speedup or round score.
All 310 workloads stay in the denominator. The report also shows the
score restricted to peers with the same reference count. The static
views count a sole valid engine as a win and show sole passes separately.

### Retained heap

On macOS, run `bash bench/run.sh heap` from the repository root.
It writes [one row per workload and engine](../../docs/benchmarks/heap.csv)
to `build/full/results/heap.csv`. The 288 single-pattern workloads include
33 compile cases, which use their validation text and the count operation.
The 21 pattern sets and the regex-redux pipeline are outside this test.

Each row uses a fresh process and the [runtime adapters](full.cc). We load
the pattern and input before taking a baseline with
`malloc_zone_statistics(nullptr, ...)`. Both heap columns subtract that
baseline from `size_in_use`.

| Column | Bytes measured |
| --- | --- |
| `prepared_bytes` | Compiled regex, adapter and reusable match storage before scanning |
| `retained_bytes` | Live heap after three scans, including any retained search caches |
| `jit_code_bytes` | Code size reported by rexc or PCRE2 after the scans, zero for engines without a JIT |

Heap measurements include allocator rounding. They exclude stack space,
static tables, executable mappings and temporary allocations freed before
sampling. Code size does not include unused space in executable pages.
Neither measure gives peak process memory.

Each scan must return the expected aggregate. A failure or a 10 s process
timeout leaves the size fields empty. The [comparison](https://gen740.github.io/rexc/benchmarks/#memory)
uses only workloads where all four engines passed with the same expected
value. Each column takes its own median over those workloads.

The 23 Dec 2026 snapshot uses [rexc fa6cece](https://github.com/gen740/rexc/tree/fa6cecea180255f502ef1ac723a6cae7191d4e11),
Rust regex 1.12.3 via rure 0.2.5, RE2 2025-11-05 and PCRE2-JIT 10.46 on
Apple M3 Max with Clang 21.1.8 and `-O3 -mcpu=native`. To refresh it,
compare `build/full/cases.csv` with `docs/benchmarks/full-cases.csv`,
copy the new `heap.csv` into `docs/benchmarks/`, update the measurement
date and revision, then run `python3 -B bench/rebar/full_report.py`.
The timing files have their own revision and stay unchanged.

### Static builds and searches

[static_time.py](static_time.py) attempts all 310 cases separately for
rexc static and CTRE. It requires CTRE in the comparison paths and a
Unix-like host with Python's child CPU accounting. Use the same CXX and
architecture flags as the dynamic run. Run timing suites sequentially.

Each distinct generated C++20 translation unit is compiled to an object
once at `-O3`. The build time is the compiler process tree's combined user
and system CPU time. It includes header parsing, instantiation and code
generation. Linking the common driver is separate. Workers build in
parallel. This single observation per translation unit is sensitive to
system load. Identical units share a SHA-256 identifier and build cost.
The build timeout is 60 seconds of wall time per unit. The published Apple
run used six workers. The Intel run used five workers with
`ulimit -v 3500000` (KiB per process) for the static adapter. Diagnostics go to
`build/full/templates/<unit>.log`. The CSV retains successful build costs
even when validation disqualifies the result from both rankings.
In the static build view, speedup is CTRE CPU time divided by rexc CPU
time for each jointly validated workload. Values above one favor rexc. The two example cards show the largest absolute CPU time
advantage for each engine in that group. Failures have no imputed time.

The [static search adapter](static_search.hh) uses `rexc/bytes.hh` and
`ctre.hpp` for byte input. Unicode uses rexc/static.hh with Unicode
16.0 tables and ctre-unicode.hpp with UTF-8 input. Both engines compile
the supplied pattern in the generated translation unit. Use
`static_time.py --engine static` or `--engine ctre` for an isolated engine
run. Filtering happens after shuffling to preserve the same relative order.
The report labels large rejected patterns by input size or rule count.
These labels describe the workload. Actual limits depend on the engine
and compiler. Open a row to see any recorded diagnostic.

A compiling expression can have different semantics. CTRE's default dot
matches newlines. For patterns containing a dot with no caret, dollar or
explicit dot-all flag the adapter uses its multiline option. Case folding
uses the same inline flag on both sides. The 21 sets use the same ordered
alternations as the dynamic run. [Regex-redux](static_redux.hh) builds
the entire pipeline in one translation unit.

After building, run both engines serially in shuffled order. The
[driver](static_driver.cc) checks each workload's reference count, then
checks all seven timed samples. The first batch doubles until it takes
at least one millisecond. For compile-model rows, static search times
measure the validation search on the supplied input. Static build times,
static search times, runtime construction and runtime search have distinct
units of work. Compare engines within one view.

### Checking Unicode versions

The pinned definitions supply several expected counts for three workloads
on the complete Unicode scalar range. For `unicode/codepoints/letters-one`,
`unicode/codepoints/letters-alt` and `wild/grapheme/codepoints`, the manifest
uses Rebar's Unicode 16.0 counts for Rust regex as the reference for rexc.
The other engines retain their upstream expectations. Check the per-engine
counts when comparing Unicode definitions.

To check the byte offset and length of every match with ICU 76.1, run the
following after preparing the inputs and building the full benchmark.

```sh
c++ -std=c++20 -O2 -Iinclude bench/rebar/check_unicode.cc \
  $(pkg-config --cflags --libs icu-i18n) -o build/full/icu
python3 -B bench/rebar/check_full.py --icu build/full/icu
```

For `letters-alt` the ICU oracle combines the five single-scalar alternatives
into one class before repeating it 100 times. This avoids enumerating
overlapping alternatives on an incomplete final run. rexc receives the
original expression. The checker rejects other Unicode data versions.

### Rendering the latest results

Run the complete suite on each CPU from the same source tree. Confirm
both machines produced the same `build/full/cases.csv` and copy it to
`docs/benchmarks/full-cases.csv`. In that directory, save the full ARM64
output as `latest.csv` and the full x86-64 output as `x86-latest.csv`.
Save the complementary runs as `complement.csv` and `x86-complement.csv`.
Save the two static runs alongside them as `static-time.csv` and
`x86-static-time.csv`. Run `python3 -B bench/rebar/full_report.py` to
generate `full.html`. Each workload dialog includes the exact regex from
the manifest, with case folding shown separately. Sets use the combined
ordered alternation. Regex-redux shows each step of the pipeline.
When updating the manifest, run `python3 -B bench/rebar/full_report.py --refresh-patterns`
after preparation and commit `patterns.json.gz` alongside the manifest.
Ordinary report builds verify every pattern digest without the input corpora.
The generator checks 1,240 original, 1,244 complementary and 620 static
records per CPU, including failures. The page links to all six result files.

For Pages, also package the two runtime directories as `arm/` and `intel/`
in `docs/benchmarks/rounds.zip`. Include the common `cases.csv` at the root
and only `latest.csv`, `complement.csv`, `plan.json`, `run.json`, `events.csv`
and `system.txt` under each architecture. Review the host descriptions
before publication. Run `python3 tools/site.py` to verify the archive against
the four runtime CSVs and generate the interactive round details.

The report always ranks all 310 workloads.
The dynamic byte and Unicode adapters use `find_all(text).count()` for
match counts. Span lengths and capture counts use ordinary `find_all`
iteration. All four views use [a1df28a](https://github.com/gen740/rexc/tree/a1df28a06193bedcc104fc45d8d672e9830b991c)
and the public matching APIs. Both CPUs ran the runtime suite first, then
the static suite with CTRE. The extra combined regex-redux timing comes
from the runtime schedule.

Both hosts built directly from the same source archive. The report verifies
the header, adapter, input and schedule digests in `arm/run.json` and
`intel/run.json` before publishing the measurements.

The current rexc adapters
check each capture with `m[i].has_value()`. Counts include group zero and
empty groups that participated in the match. Validation warms the compiled
pattern and lazy tables before measurement.

## Original byte-mode subset

The [manifest](../../docs/benchmarks/external-cases.csv) lists 50 byte-mode
definitions from [rebar at 463d00f](https://github.com/BurntSushi/rebar/tree/463d00f31887e84c38467805b9e3122c314b9521/benchmarks/definitions).
The patterns, haystacks and aggregate expectations come from upstream.
This project selects the subset and supplies the C++ adapters and timing loop.
The comparisons are local runs. They are independent of upstream scores.

## Run the original 50 byte workloads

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
Rebuild the report with `python3 -B bench/comparison/report.py`. Keep the
`v0.1.0-*.csv` release inputs and `pre-padding-*.csv` cost snapshots unchanged.
Update the measured revision in `bench/comparison/report.py` with the data.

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
The runner checks the expected count before and during timing. Compare `before_ns` and `after_ns`
in the resulting CSV for each workload and engine.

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
  weight. The original chart uses 17 preselected
  byte-mode cases with identical syntax. This list is fixed in `suite.py`.
  The full report independently attempts every workload on each engine,
  including Mariomka email, which CTRE 3.11.0 rejected on Apple Clang. No static cases contribute to the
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

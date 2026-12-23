# Run the benchmarks

Run `python3 -B bench/compile_headers.py --cxx clang++` to compare the
C++20 syntax-only cost of each public header. The script compiles an otherwise
empty translation unit in shuffled order and reports five-round medians. It
does not measure regex template instantiation, linking or runtime pattern
compilation.

Run from the repository root. Use `nix develop` or `direnv allow` for the
[development shell](../docs/testing.md#build-and-test).

## Match and compile costs (rexc only)

`quick` measures date validation and year extraction with static and dynamic
patterns, then times runtime compilation and first use. It needs Bash,
CMake 3.20+ and a C++20 compiler with Make or Ninja.

```sh
bash bench/run.sh quick
bash bench/run.sh planner
```

| Output in `build/bench-local/` | What to read |
| --- | --- |
| `match.txt` | Nanoseconds per full match or year extraction, excluding compilation |
| `compile.csv` | Compile latency, allocations, native code size and first use |
| `planner.csv` | Timing changes across adjacent bounds, alternatives and input lengths |

`compile_search_ns` and `compile_test_ns` each include compilation of a fresh
expression plus its first successful operation. Both exclude destruction.
The existing `new_calls` column counts allocations through both `REXC_MALLOC`
and C++ `operator new` so it remains comparable across the allocator change.

The planner checks 2–64 alternatives on three 4 KiB inputs. It times a
miss with no matching initials, 512 near misses and a count of 512 hits.
It warns on changes of 2× or more. Repeat on an idle host before
attributing a jump to the engine. Timing warnings do not fail the run.

To reproduce the [18-pattern JIT measurements](../docs/engine/jit.md#compilation-and-first-use),
run the driver on a quiet machine. The M3 Max used Clang 21.1.8 with
`-mcpu=native`. The Core i9-9880H used GCC 15.2 with `-march=native` and
`taskset -c 2` for execution.

```sh
mkdir -p build
clang++ -std=c++20 -O3 -DNDEBUG -mcpu=native -Iinclude bench/local/compile.cc -o build/compile
build/compile > build/jit-compile.csv
```

## Cases outside Rebar

Run `bash bench/run.sh edges` with Nix and a C++20 compiler on macOS or Linux.
On Linux, set `BENCH_CPU=2` to pin the process to logical CPU 2.

The suite has 427 workloads. Of these, 187 run through both the static
and dynamic public APIs. The two passes use identical expressions, inputs
and expected byte offsets. Their scores stay separate from Rebar.

| Files in `build/edges/` | Cases | Inputs |
| --- | ---: | --- |
| edges.csv, static.csv | 40 | [Repetitions, captures and multilingual matches](edges/workloads.hh) |
| edges-text.csv, static-text.csv | 43 | [Changing alphabets and mixed UTF-8 widths](edges/text_cases.hh) |
| edges-prose.csv, static-prose.csv | 44 | [Names, prose, emoji and log lines](edges/prose_cases.hh) |
| edges-records.csv, static-records.csv | 36 | [Short records and early or absent hits](edges/records.hh) |
| edges-mixed.csv, static-mixed.csv | 24 | [Alternate scripts, decomposed marks, wrapped lines and ambiguous captures](edges/mixed_cases.hh) |
| bytes.csv, bytes-alternate.csv | 153 + 55 | [Byte searches and counts on two input distributions](edges/byte_cases.hh) |
| sets.csv | 32 | [All matching IDs for 100 or 1,000 patterns](edges/byte_sets.hh) |

The first five rows compare rexc with Rust regex and PCRE2-JIT. The byte
suite adds RE2 and, for Boolean searches, Vectorscan. Set searches compare
individual rexc calls, experimental RegexSet, Rust RegexSet and Vectorscan.
Duplicate patterns have distinct IDs. Each matching ID occurs once.

Check the median and the seven samples in each CSV. Engines warm up and
calibrate batches to at least 1 ms, then rotate through a shuffled order.
Every batch checks the expected spans, count or ordered IDs. Timings are
nanoseconds per call after compilation and first-use setup. Synthetic
inputs can repeat far more often than prose, so inspect both distributions.

### Stress-test large wins

After preparing the [full suite](#full-rebar-comparison), use a new output
directory for each binary.

```sh
python3 -B bench/edges/perturb.py build/full/compare build/edges/perturbed
```

[These 116 cases](edges/perturb.py) vary repetition bounds, near misses,
suffix frequency, line breaks and Unicode composition. The four engines
run in the same shuffled blocks as Rebar. Start with `gaps.csv` for the
largest slowdowns against a passing peer. See `results.csv` for expected
outputs and timings, `events.csv` for individual turns and `cases.csv` for
the mapping to each expression and subject in `inputs/`. The run summary
in `run.json` includes the binary digest, host, schedule and number of
workloads with a passing peer. A validated rexc result also wins if all
three peers time out. These wins appear in `timeout_wins` without a ratio.

For repetitions that end in an empty alternative, rexc can report a final
empty match immediately after a nonempty match. The peer adapters skip it.
Compare total matched bytes on successful runs and match counts on inputs
that produce only empty matches. Compare timings within one operation.
These synthetic cases do not contribute to the 310 Rebar results.

### Real C++ source

Run `bash bench/run.sh source` with Python 3.11+ and Git history that
includes `a378847`. It joins 85 C++ headers from that revision in path
order, omits the generated Unicode data and checks the SHA-256 of the
733,778-byte input. It runs the same expressions on a second input of
276,120 bytes from 28 test and benchmark programs. [The 28 patterns](edges/source.py) cover identifiers,
C++ names, array indices, quotes and line-based searches. Python's byte
regex engine supplies the expected counts.

In `build/edges/`, `source.csv` and `programs.csv` contain the four engines'
samples and failures. Each `-events.csv` file records the order, setup and
seven rounds. These use the same measurement process as the Rebar runs.

## Full Rebar comparison

Use macOS or Linux with Git, Python 3.11+, Nix with `nix-command` enabled
and a C++20 compiler. The first run downloads the pinned Rebar checkout
and engine dependencies. Allow time and memory for hundreds of C++ builds.

```sh
export CXX=clang++  # Use g++ on the Linux reference host.
bash bench/run.sh check
JOBS=4 bash bench/run.sh rebar
```

`check` prepares 310 workloads, checks the original 50 inputs and tests
the four runtime adapters. It is optional. `rebar` runs those checks,
then measures both phases on the current CPU. Lower `JOBS` if parallel
static builds exhaust memory. Run the suites sequentially.

| Run separately | Output in `build/full/results/` | Engines |
| --- | --- | --- |
| `bash bench/run.sh dynamic` | `latest.csv`, `complement.csv` | rexc, Rust regex, RE2, PCRE2-JIT |
| `bash bench/run.sh static` | `static-time.csv` | rexc static, CTRE |
| `bash bench/run.sh heap` (macOS) | `heap.csv` | rexc, Rust regex, RE2, PCRE2-JIT |

The [heap test](rebar/README.md#retained-heap) runs separately from
`rebar`. It measures live allocations after setup and after three scans
for each of 288 single-pattern workloads. [Explore the results](https://gen740.github.io/rexc/benchmarks/#memory).

The dynamic run alternates four persistent workers for seven rounds per
workload and operation. It saves the schedule, environment and execution
log alongside the two CSV files. On Linux, `BENCH_CPU=2 bash bench/run.sh dynamic`
pins the timed run to logical CPU 2. Choose an available CPU on your machine.
See [runtime results](rebar/README.md#runtime-results) for the two-host report.
The static file contains both compiler CPU time and search time.
Check `status` and `detail` before comparing timings. A completed run can
include rejections, mismatches and timeouts.

Rerunning a suite replaces its local result files. Published snapshots stay
unchanged. To update the [report](https://gen740.github.io/rexc/benchmarks/),
run the same revision on both CPUs and follow the
[rendering instructions](rebar/README.md#rendering-the-latest-results).

## Directory guide

| Directory | Purpose |
| --- | --- |
| [local/](local/) | Date matching, compile costs and planner sweeps |
| [edges/](edges/) | Unicode, ambiguous captures, runs and overlapping pattern IDs |
| [rebar/](rebar/README.md) | Full comparison, selected byte workloads and report generation |
| [comparison/](comparison/README.md) | Synthetic microbenchmarks, JIT costs and shared Nix dependencies |
| [pressure/](pressure/README.md) | Repetition, state growth and capture stress tests |
| [research/](research/README.md) | Experimental engines and archived measurements |

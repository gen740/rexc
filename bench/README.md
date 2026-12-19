# Run the benchmarks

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

The planner warns on changes of 2× or more. Repeat on an idle host before
attributing a jump to the engine. Timing warnings do not fail the run.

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
| [rebar/](rebar/README.md) | Full comparison, selected byte workloads and report generation |
| [comparison/](comparison/README.md) | Synthetic microbenchmarks, JIT costs and shared Nix dependencies |
| [pressure/](pressure/README.md) | Repetition, state growth and capture stress tests |
| [research/](research/README.md) | Experimental engines and archived measurements |

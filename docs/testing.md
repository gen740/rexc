# Testing and benchmarks

Start with the native test suite, then run the external checks or reproduce the
[benchmark results](benchmarks/full.html) for your platform.

## Build and test

With Nix flakes, run `nix develop` for Clang, CMake, Ninja, Git and Python
with Markdown and Pygments. If your shell has the direnv hook, run
`direnv allow` once to load the same tools on entry.

Add `include/` to your include path. With CMake, you can also use
`add_subdirectory(rexc)` and `target_link_libraries(app PRIVATE rexc::rexc)`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### External tests and WebAssembly

Run `bash tests/headers.sh` to verify header isolation. It also builds
[static and runtime examples](../tests/nostd.cc) for both alphabets without
C++ library headers, exceptions or RTTI and links them with the C driver.
Set `REXC_REQUIRE_JIT=1` to require a native verifier in that executable.

The [differential test](../tests/differential.cc) checks match spans and
capture offsets against the ordered NFA, including SIMD boundaries,
nonzero start offsets, missing and empty groups in counted buffers, and
1,200 generated alternations.
The native [hardening test](../tests/hardening.cc) exercises both machine
code emitters, parser limits and generated patterns. To replay a seed,
run `build/rexc_hardening 740`.

The [edge tests](../tests/edges.cc) compare the dynamic matcher with the
ordered NFA on malformed UTF-8, ambiguous captures, periodic inputs and
cache exhaustion. They also check scalar classification across the entire
Unicode range. The [static tests](../tests/static_edges.cc) compare byte
offsets and every capture with the ordered matcher. The
[byte tests](../tests/byte_edges.cc) include alternate inputs, early exits
and count-cache limits. [Pattern set tests](../tests/experimental.cc) check overlapping
IDs against separate byte searches.

Run `bash bench/run.sh edges` for the 427 additional workloads or
`bash bench/run.sh source` for 28 searches on each of two C++ corpora.
[Inputs and methods](../bench/README.md#cases-outside-rebar) are
documented separately from the Rebar scores.

The [CI workflow](../.github/workflows/ci.yml) covers Linux, macOS, a portable
ASan/UBSan build and Emscripten. To run all 345 cases from the
[Fowler tables in Rust regex 1.12.3](https://github.com/rust-lang/regex/tree/1.12.3/testdata/fowler),
use Python 3.11 or later. The generator checks the archive SHA-256 before
reading the basic, nullsubexpr and repetition tables. For offline runs,
pass `--archive path/to/regex-1.12.3.tar.gz` to the generator.

```sh
python3 tests/fowler.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DREXC_ENABLE_FOWLER=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The runner checks first-match and capture offsets, including unmatched
groups. This is a subset of the upstream repository's tests.

With the fixture generated and `em++` and Node.js on PATH, run
`tests/wasm.sh` to execute the core, search and Fowler tests twice, once with
scalar code and once with `-msimd128`. Wasm uses the portable backend.
The script also links and runs both variants with `-nostdinc++ -nostdlib++
-fno-exceptions -fno-rtti`. The hosted tests use exceptions for their oracles.

## Run benchmarks

Measure date validation, year extraction and runtime compilation with rexc
alone. Run from the repository root with CMake 3.20+ and a C++20 compiler.

```sh
bash bench/run.sh quick
```

For all 310 workloads, install Git, Python 3.11+ and Nix with
`nix-command` enabled. Run on an idle macOS or Linux host.

```sh
export CXX=clang++  # g++ on Linux
bash bench/run.sh check
JOBS=4 bash bench/run.sh rebar
```

`check` validates the setup. The full run repeats those checks and writes
the CSVs, schedule and execution logs to `build/full/results/`. Use `dynamic` or `static` instead of
`rebar` to measure just one suite. See the [benchmark guide](../bench/README.md)
for outputs, prerequisites and the directory layout.

## Reading the Rebar results

[Full Rebar](benchmarks/full.html) ranks the same 310 workloads in four views.
Select a row to see its pattern, expected counts and failures.

| Patterns | Search | Compilation |
| --- | --- | --- |
| Runtime | [Warm search](benchmarks/full.html#scan) | [Pattern and JIT setup](benchmarks/full.html#compile) |
| Static | [Precompiled search](benchmarks/full.html#search) | [Compiler CPU time](benchmarks/full.html#build) |

On macOS, run `bash bench/run.sh heap` for the separate
[memory comparison](benchmarks/full.html#memory). Select a workload to
compare live heap before and after searching. The
[CSV](benchmarks/heap.csv) includes every attempt and its validation status.

On December 22, 2026 (UTC), [`a1df28a`](https://github.com/gen740/rexc/tree/a1df28a06193bedcc104fc45d8d672e9830b991c)
passed all 310 runtime workloads on both CPUs. Every runtime comparison had
at least one other correct result. All engines split grep inputs into lines.

**Workloads won by rexc**

| CPU | Runtime search | Runtime compile | Static search | Static compile |
| --- | ---: | ---: | ---: | ---: |
| Apple M3 Max | 309 / 310 | 307 / 310 | 228 / 310 | 71 / 310 |
| Intel Core i9-9880H | 310 / 310 | 310 / 310 | 232 / 310 | 72 / 310 |

On ARM64, Rust regex led the `opt/reverse-inner/email` search at 76.94 µs
versus 79.67 µs for rexc. RE2 led one compile case and PCRE2-JIT led two.

rexc static and CTRE both passed 218 workloads on ARM64 and
216 on Intel. Static win totals include cases where only rexc passed
(61 on ARM64 and 64 on Intel).

The [seven-round report](https://gen740.github.io/rexc/benchmarks/rounds.html)
shows the original runtime samples and execution order. Intel ran on
logical CPU 2 with Turbo enabled. Frequency varied within rounds.
No sample was replaced.

The [fast path review](benchmarks/paths.html) covers an earlier revision
and includes 116 additional ARM64 workloads.

[Timing and scoring](benchmarks/full.html#method) ·
[Reproduction steps](../bench/rebar/README.md) ·
[Unicode validation](../bench/rebar/README.md#checking-unicode-versions)

## Focused tests

- [JIT break-even](engine/jit.md#when-does-jit-pay-off) for repeated matches
- [Stress cases](engine/stress.md) for nested repetitions and capture checks
- [Cases outside Rebar](../bench/README.md#cases-outside-rebar) for multilingual text, captures and pattern sets

For interactive stress charts and the [11 microbenchmarks](../bench/comparison/README.md),
open `docs/benchmarks/index.html` locally.

## Planner sensitivity

Run the [planner sweep](../bench/local/planner.cc) on a quiet host. It varies
repeat bounds, alternative counts and UTF-8 input sizes.

```sh
bash bench/run.sh planner
```

Each point uses seven batches. Compilation includes destruction. Search
measures warm misses. Repeat any 2× jump reported on stderr before
attributing it to a plan change. CI fails on incorrect matches.

## Documentation

Use Python 3.11 or later. From the repository root, install the documentation
dependencies, regenerate the benchmark report and build the site.

```sh
python3 -m pip install -r tools/requirements.txt
python3 -B bench/comparison/report.py
python3 -B bench/rebar/full_report.py
python3 tools/site.py
```

The builder runs the C++ examples, verifies the overview output and checks
links. CI publishes `build/site/` after the native, Wasm and documentation
jobs pass on `main`.

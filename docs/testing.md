# Testing and benchmarks

The [full Rebar comparison](benchmarks/full.html) covers 310 upstream
workloads, including compilation, Unicode and multi-pattern inputs. It
reports failed validation and timeouts alongside the timings. The
[challenge set](benchmarks/full.html#guard) and
[original 50](benchmarks/full.html#latest) filters select subsets of the same results. See the
[reproduction instructions](../bench/rebar/README.md).

The checked-in timings predate the public API migration. The current
runtime adapter uses the same line splitter for all four engines. It calls
`contains(line)` for grep and reads the optional capture slots of each
match for capture counts. Rerun all engines together for new comparisons.

The report compares the same 310 workloads on each CPU in four views.
[Compile time](benchmarks/full.html#compile) and [search time](benchmarks/full.html#scan)
compare the four runtime engines. [Static compile time](benchmarks/full.html#build)
and [static search time](benchmarks/full.html#search) compare rexc with CTRE.
Both search views use the supplied validation text for the 38 upstream
compile definitions. Regex-redux separates construction of 15 expressions
from execution of the precompiled pipeline. A mismatch or timeout disqualifies that engine alone. Sole passes
are listed separately and included in the score. Rows with no winner
stay in the denominator. Select a workload for expected counts and errors.

Static compile time measures compiler CPU time for one object build per
distinct translation unit. Static search, runtime compilation and runtime
search show medians of seven samples. Those three measurements each
allow 10 seconds per engine and workload, including validation and warm-up.
The C++ compiler has a separate 60-second limit per translation unit. Validation warms DFA caches, so the
first search may take longer. Unicode workloads use Unicode 16.0 in both
static and dynamic builds. Byte workloads select `rexc::bytes`. The [ICU check](../bench/rebar/README.md#checking-unicode-versions)
compares individual byte spans on three version-dependent inputs.

## Build and test

Add `include/` to your include path. With CMake, you can also use
`add_subdirectory(rexc)` and `target_link_libraries(app PRIVATE rexc::rexc)`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DREXC_BUILD_BENCH=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/rexc_bench
./build/rexc_compile_bench
```

The benchmark cycles through four date strings and measures full-match tests
and year extraction separately. It excludes pattern compilation time.

### External tests and WebAssembly

The native [differential test](../tests/differential.cc) compares static,
dynamic and portable matches with the unfiltered Thompson matcher.
It checks capture offsets and nonzero search positions, including inputs
around the 16-byte prefix and 32-byte block boundaries. A changed byte
inside the prefix or immediately after it must still affect the match.
An independent seed mixes 1,200 alternations with optional, lazy, captured
and literal branches. The test compares each result with the ordered NFA
in all three match modes, including the address of every captured span.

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
For standalone Emscripten builds use `-fexceptions` and link with
`-sSTACK_SIZE=2097152`, as in the test script.

## Engine comparison

Compare the [optimized build](benchmarks/index.html) with the
[unmodified v0.1.0 release](benchmarks/v0.1.0.html) on ARM64 and x86-64.
The [Stress matrix](benchmarks/index.html#stress) uses `b1b879d` and
compares 20 workloads on both hosts. Select a pattern, outcome and size,
then use **Link to this result** to share that selection. The other
optimized benchmarks retain their `2987a6c` measurements.
Scores use the fastest median in each run as their reference. Use the
[before-and-after timings](benchmarks/assembly.md#assembly) for absolute changes.
The [external suite](../bench/rebar/README.md) compares four dynamic engines on
50 selected rebar workloads and two static engines on a shared subset of 17.
It includes a standalone byte-mode KLV runner. The
[eleven synthetic microbenchmarks](../bench/comparison/README.md) separately
compare rexc with CTRE, PCRE2-JIT, RE2, Vectorscan, Rust regex and
`std::regex`. The [assembly analysis](benchmarks/assembly.md) connects
the measurements with compiler output and operation counts.

For one-off runtime patterns, try `rexc::no_jit`. For repeated
checks, compile once and reuse the result. The [cost comparison](benchmarks/index.html#cost)
estimates how many successful tests recover the cost of code generation.

The [compilation benchmark](../bench/compile.cc) measures warm compilation
latency, C++ heap allocations and generated instruction bytes separately
from matching. See the [JIT results](benchmarks/index.html#cost).

## Planner sensitivity

The [planner sweep](../bench/planner.cc) varies greedy bounds from 1 to
100, literal choice counts from 2 to 64 and valid UTF-8 subjects from
16 to 65,536 bytes. Run it on a quiet host with GCC or Clang.

```sh
c++ -O3 -std=c++20 -Iinclude bench/planner.cc -o build/planner-sweep
build/planner-sweep > build/planner-sweep.csv
```

Each point reports the median of seven timed batches. Compilation includes
destruction. Searches measure a warmed miss. The input-size sweep reports
nanoseconds per byte. Adjacent changes of at least 2× in either direction
produce warnings on stderr. Repeat a warning before attributing it to a
plan change. CI fails on incorrect matches. The search tests separately
check hits, source order, starting addresses and full-match fallback
against the ordered NFA.

## Documentation

Use Python 3.11 or later. From the repository root, install the documentation
dependencies, regenerate the benchmark report and build the site.

```sh
python3 -m pip install -r tools/requirements.txt
python3 -B bench/comparison/report.py
python3 tools/site.py
```

Pygments highlights fenced code at build time. The builder compiles and
runs every C++ example in the README and API reference,
checks local links, and writes the static site to `build/site/`. CI publishes
that directory to GitHub Pages after the native, Wasm and documentation jobs
pass on `main`.

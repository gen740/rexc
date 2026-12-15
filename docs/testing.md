# Testing and benchmarks

The [full Rebar comparison](benchmarks/full.html) covers 310 upstream
workloads, including compilation, Unicode and multi-pattern inputs. It
reports failed validation and timeouts alongside the timings. The
[challenge set](benchmarks/full.html#guard) and
[original 50](benchmarks/full.html#latest) filters select subsets of the same results. See the
[reproduction instructions](../bench/rebar/README.md).

The full report attempts 310 workloads on each CPU in both static and
dynamic modes. The first view counts the fastest valid engine on every
row. A mismatch or timeout disqualifies that engine alone. Sole passes
are listed separately and included in the score. Rows with no winner
stay in the denominator. Select a workload for expected counts and errors.

Static compile time measures compiler CPU time for one object build per
distinct translation unit. Static search, runtime compilation and runtime
search show medians of seven samples. Validation warms DFA caches, so the
first search may take longer. The static UTF-8 API lacks the runtime
Unicode property tables. In particular, its ASCII word classes and
boundaries can give different results on non-ASCII text. The [ICU check](../bench/rebar/README.md#checking-unicode-versions)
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

For one-off runtime patterns, try `rexc::Backend::portable`. For repeated
checks, compile once and reuse the result. The [cost comparison](benchmarks/index.html#cost)
estimates how many successful tests recover the cost of code generation.

The [compilation benchmark](../bench/compile.cc) measures warm compilation
latency, C++ heap allocations and generated instruction bytes separately
from matching. See the [JIT results](benchmarks/index.html#cost).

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

# Regex stress matrix

This is a separate experiment from the Rebar leaderboard. Use the same byte
inputs for all seven engines. Each architecture has 18 patterns, two outcomes,
nine lengths and 2,268 cells. The companion dynamic baseline has 324 cells.

## Reproduce

Run on macOS or Linux in a checkout with the comparison dependencies. The
paths file is also created by [the main comparison script](../comparison/run.sh).

```sh
set -eu
mkdir -p build/comparison build/pressure/before
nix build --impure --no-link --print-out-paths -f bench/comparison/deps.nix > build/comparison/paths
git archive 124a624 include/rexc | tar -x -C build/pressure/before
export CXX=clang++  # g++ on the Intel reference host
HEADERS=build/pressure/before/include bash bench/pressure/run.sh --baseline
bash bench/pressure/run.sh
```

Use the same runner from the current checkout for both builds. Copy
`build/pressure/pressure.csv` and `build/pressure/baseline.csv` to
`docs/benchmarks/pressure.csv` and `docs/benchmarks/pressure-before.csv`.
The Intel filenames have an additional `x86-` prefix. Run
`python3 -B bench/comparison/report.py` to validate and render the snapshots.

## What is measured

- [Patterns](cases.inc) include five pairs with and without capture requests.
  In full-match mode use `test` for Boolean results and `match` for captures.
  The two cache cases use unanchored Boolean search. PCRE2-JIT and Rust use
  absolute anchors for full matches. RE2 uses Latin-1, Rust uses byte mode.
  The [adapters](worker.cc) reuse match data where possible.
- Every subject is exactly *n* + 2 bytes. Repeats use *n* copies of `a`,
  then `ab` or `!b` (choice uses `ac` or `!c`). Keeping the final required
  literal prevents a simple missing-literal shortcut. Equals replaces the
  middle byte of a run with `=` for hits only. Empty inner paths test
  progress, termination and the interpretation of the final capture.
- State cases vary overlapping suffix windows using a fixed xorshift32
  stream of `a` and `b`. A forced byte at the required distance from
  the end controls acceptance. Only the final byte of the search inputs
  is `z`. The late-overflow version starts with a run of `b` and varies
  the final 258 bytes. A classical subset construction can need exponentially
  many histories as the suffix width grows. Input length and suffix width
  are different variables.
- [The controller](run.py) shuffles cases and engines at each length with a
  fixed seed. Each cell runs in a fresh process with a one-second wall
  budget including startup and setup. Warm-up doubles the batch size until
  at least 0.5 ms elapses. Timings are the median of five batch means,
  excluding compilation, initial validation, warm-up and I/O. They include
  API calls and output consumption. The two builds run separately. Small
  differences can reflect machine or process variation.
- Each cell checks the constructed hit or miss and consumes a signature
  of all requested capture spans, distinguishing an empty group from an
  absent one. The unaccelerated ordered NFA independently checks the
  expected outcome and supplies the reference signature. A `groups` cell
  agrees on acceptance but has a different signature. Empty repetitions
  can produce different final groups across engines. These times are
  annotated and excluded from equivalent-result comparisons.
- A reported resource limit, timeout or OS signal stops just that
  engine/pattern/outcome series. Longer sizes remain skipped. A signal
  describes process termination and does not identify its cause. Failures
  are never assigned synthetic durations. Any failed rexc check aborts
  the run. The historical Vectorscan case remains in the original table.
- [Counters](trace.py) come from a separate instrumented dynamic build on
  the same inputs. Visits include duplicate paths, copies count transfers
  into the next capture bank, and bytes count logical slot writes. They
  exclude result materialization and hardware cache traffic. Lazy steps
  exclude native skips. Fallback and resume offsets are absolute bytes.
  No third-party internal counters are inferred from timings.

## Interpretation

The input families stress choices made by backtracking VMs, ordered NFA
thread lists and eager or lazy DFAs. Production engines can switch algorithms.
Neither a time limit nor a small sample of timings proves asymptotic behavior.
The run-skipping benefit depends on long identical byte runs. The state
benchmarks use a fixed history width for each length sweep. The cache
experiment observed a single overflow per search. It measures replay cost,
not repeated eviction or hardware-cache thrashing.

## Regression checks

The supplemental seven-round Rebar runs retained all 50 dynamic and 17
static wins on each host. These checks leave the published Rebar snapshot
unchanged. On ARM64, `easy0-1k` was slower than the published build.
In a separate 30-run check alternating the order of three builds, the median
was 21.84 ns on `2987a6c`, 27.04 ns on `124a624` and 27.04 ns with the
stress changes. The gap predates this experiment.

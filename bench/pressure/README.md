# Regex stress matrix

This is a separate experiment from the Rebar leaderboard. Use the same byte
inputs for all seven engines. Each architecture has 20 workloads, two outcomes,
nine lengths and 2,520 cells. The companion baseline covers both rexc
variants in 720 cells. One expression has two input distributions.

## Reproduce

Run on macOS or Linux in a checkout with the comparison dependencies. The
paths file is also created by [the main comparison script](../comparison/run.sh).

```sh
set -eu
mkdir -p build/comparison
nix build --impure --no-link --print-out-paths -f bench/comparison/deps.nix > build/comparison/paths
mkdir -p build/pressure/base
git archive 4605b8a include | tar -x -C build/pressure/base
export CXX=clang++  # g++ on the Intel reference host
HEADERS=build/pressure/base/include bash bench/pressure/run.sh --baseline
bash bench/pressure/run.sh
```

Use the same driver from the current checkout for both builds.
The December 14 baseline uses the headers from commit `4605b8a`.
Both builds include the same compiler and JIT checks. The current build adds
cycle skipping, capture prechecks, suffix scans and ARM64 literal
improvements. Copy
`build/pressure/pressure.csv` and `build/pressure/baseline.csv` to
`docs/benchmarks/pressure.csv` and `docs/benchmarks/pressure-before.csv`.
The Intel filenames have an additional `x86-` prefix. Run
`python3 -B bench/comparison/report.py` to validate and render the snapshots.

## What is measured

- [Patterns](cases.inc) include five pairs with and without capture requests.
  In full-match mode use `test` for Boolean results and `match` for captures.
  The three cache cases use unanchored Boolean search. PCRE2-JIT and Rust use
  absolute anchors for full matches. RE2 uses Latin-1, Rust uses byte mode.
  The [adapters](worker.cc) reuse match data where possible.
- Every subject is exactly *n* + 2 bytes. Repeats use *n* copies of `a`,
  then `ab` or `!b` (choice uses `ac` or `!c`). Keeping the final required
  literal prevents a simple missing-literal shortcut. The additional
  `choice_periodic` workload keeps the `choice_tags` expression and suffix
  while replacing the first *n* bytes with repeating `ab`. Equals replaces the
  middle byte of a run with `=` for hits only. Empty inner paths test
  progress, termination and the interpretation of the final capture.
- State cases vary overlapping suffix windows using a fixed xorshift32
  stream of `a` and `b`. A forced byte at the required distance from
  the end controls acceptance. Only the final byte of the search inputs
  is `z`. For n > 256 both `cache_late` and `cache_overflow` start with a run
  of `b` and vary the last 258 bytes. The terminal `z|y` choice can use
  a one-byte class. The `z|yy` control keeps the cache and handoff active
  on the same input by requiring distinct branch widths.
  A classical subset construction can need exponentially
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
- [Counters](trace.py) come from a separate instrumented build of both variants on
  the same inputs. Visits include duplicate paths, copies count transfers
  into the next capture bank, and bytes count logical slot writes. They
  exclude result materialization and hardware cache traffic. Lazy steps
  exclude bytes skipped by native or portable cycles and all Boolean
  full-match work. Fallback and resume offsets are absolute bytes.
  No third-party internal counters are inferred from timings.

## Interpretation

The input families stress choices made by backtracking VMs, ordered NFA
thread lists and eager or lazy DFAs. Production engines can switch algorithms.
Neither a time limit nor a small sample of timings proves asymptotic behavior.
Capture skipping requires stable offsets on uniform or alternating runs. The state
benchmarks use a fixed history width for each length sweep. The cache
control observed one overflow per long search. Compare `lazy_steps`
to see the cost of reaching it. Check `fallback_at` against `resume_at`
to detect replay after the transfer.

## Short and periodic runs

Speedup is the geometric mean of the before/after time ratios for nine
capture workloads, each with a hit and a miss. Each row covers 18 medians
per size, including the alternating choice workload.

| Host and variant | 16 | 24 | 32 | 64 | 256 |
|---|---:|---:|---:|---:|---:|
| M3 Max static | 23.03× | 31.57× | 38.76× | 82.22× | 305.16× |
| M3 Max dynamic | 15.06× | 21.16× | 26.95× | 53.06× | 200.70× |
| i9-9880H static | 20.55× | 28.97× | 36.18× | 74.05× | 282.21× |
| i9-9880H dynamic | 11.00× | 15.13× | 19.11× | 38.95× | 149.01× |

Misses account for much of this gain. At n = 16 through 256, all nine
capture workloads rejected misses with zero NFA visits and zero slot
copies on both hosts. The dynamic medians ranged from 6.3 to 10.7 ns
on ARM64 and from 12.3 to 26.4 ns on Intel. For longer inputs the
required-byte scan is capped to limit extra work on hits. A long
`equals_tags` miss still visits 36 instructions.

At n = 65,536 the alternating choice hit went from 294,910 logical
capture-bank copies to 43. Dynamic time fell from 4.05 ms to 1.95 µs
on ARM64 and from 4.53 ms to 2.64 µs on Intel. This input repeats one
exact pair. Arbitrarily mixed text may still require per-byte simulation.
For the five capture-free repeat workloads, dynamic hits took
1.24–1.30 µs on ARM64 and 1.57–1.73 µs on Intel at this size.

For `cache_late`, the final class now locates the boundary of the run.
At n = 65,536 dynamic hits took 1.44 µs on ARM64 and 3.00 µs on Intel.
The unequal-width `cache_overflow` control still exhausts the lazy
cache. Both variants took 94 scalar DFA steps and resumed at the failed
transition at byte 65,369 on each host.

## Rebar control

Seven rounds kept 50/50 dynamic and 17/17 static wins on each machine.
The published Rebar leaderboard is a separate historical snapshot.
On ARM64, `easy0-1k` took 19.44 ns versus the published 21.20 ns.
A separate 30-run comparison alternating build order measured 19.59 ns
here, 27.06 ns before this change and 21.89 ns on the archived build.
Long literals with repeated initial bytes use the final byte for the
first probe. Both long-needle medians stayed within 1% of the archive
in the seven-round comparison.

On Intel, `match-class` took 32.02 ns versus the published 27.65 ns.
In a 30-run alternating comparison against the immediately preceding
local build it took 29.65 ns versus 29.11 ns. These measurements do
not establish a regression-free result on every input.

## Historical regression checks (d8c1fac)

The supplemental seven-round Rebar runs retained all 50 dynamic and 17
static wins on each host. These checks leave the published Rebar snapshot
unchanged. On ARM64, `easy0-1k` was slower than the published build.
In a separate 30-run check alternating the order of three builds, the median
was 21.84 ns on `2987a6c`, 27.04 ns on `124a624` and 27.04 ns with the
stress changes. The gap predates this experiment.

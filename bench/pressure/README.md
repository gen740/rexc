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
mkdir -p build/pressure/base build/pressure/current
git archive 4605b8a include | tar -x -C build/pressure/base
git archive b1b879d include | tar -x -C build/pressure/current
export CXX=clang++  # g++ on the Intel reference host
HEADERS=build/pressure/base/include bash bench/pressure/run.sh --baseline
HEADERS=build/pressure/current/include bash bench/pressure/run.sh
```

Use the same driver from the current checkout for both builds.
The December 15, 2026 matrix uses `b1b879d`. The December 14 baseline
uses `4605b8a`. The comparison includes run skipping, capture prechecks,
suffix scans and [capture boundary analysis](../../docs/implementation.md#deriving-captures-from-a-full-match).
To publish both builds, copy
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
  absent one. Only the separate trace worker includes the [NFA reference](reference.hh).
  The unaccelerated ordered NFA independently checks the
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
The engine can derive captures from a verified match span. When it needs
the ordered runner, skipping a uniform or alternating run requires stable
capture updates. The state
benchmarks use a fixed history width for each length sweep. The cache
control observed one overflow per long search. Compare `lazy_steps`
to see the cost of reaching it. Check `fallback_at` against `resume_at`
to detect replay after the transfer.

## Short captured matches at b1b879d

Open the [ARM64 result](https://gen740.github.io/rexc/benchmarks/?case=split_tags&outcome=hit&n=24&cpu=arm64#stress)
or the [Intel result](https://gen740.github.io/rexc/benchmarks/?case=split_tags&outcome=hit&n=24&cpu=x86-64#stress).
For `split_tags` (`((a+?)(a+))+b`), the input at n = 24 is 25 copies
of `a` followed by `b`. The three groups occupy byte ranges `[0,25)`,
`[0,1)` and `[1,25)`. All seven engines returned equivalent results.

| Host | n | rexc dynamic | rexc static | CTRE | PCRE2-JIT |
|---|---:|---:|---:|---:|---:|
| M3 Max | 16 | 18.02 ns | 11.28 ns | 10.54 ns | 23.92 ns |
| M3 Max | 24 | 21.91 ns | 13.51 ns | 12.27 ns | 28.93 ns |
| M3 Max | 32 | 23.42 ns | 16.21 ns | 14.18 ns | 33.35 ns |
| M3 Max | 64 | 23.06 ns | 16.56 ns | 23.90 ns | 50.24 ns |
| M3 Max | 256 | 27.48 ns | 19.91 ns | 82.43 ns | 180.75 ns |
| i9-9880H | 16 | 42.96 ns | 13.67 ns | 15.25 ns | 50.39 ns |
| i9-9880H | 24 | 46.43 ns | 14.82 ns | 18.02 ns | 56.47 ns |
| i9-9880H | 32 | 48.03 ns | 17.72 ns | 20.06 ns | 65.24 ns |
| i9-9880H | 64 | 50.17 ns | 19.45 ns | 26.96 ns | 84.24 ns |
| i9-9880H | 256 | 53.17 ns | 22.48 ns | 34.67 ns | 233.68 ns |

At `6316745`, the DFA checked one byte at a time below 96 input bytes.
That made the static n = 64 hit slower than n = 256 on both hosts.
The new runner verifies the first 16 bytes once. When a transition
returns to the same state inside that prefix, it can skip to the end
of the prefix and continue checking the run in 32-byte blocks.
This applies to every plotted `split_tags` hit, including n = 16
(17 copies of `a` followed by `b`).

At n = 64, static time fell from 104.67 to 16.56 ns on ARM64 and
from 90.91 to 19.45 ns on Intel. Dynamic time fell from 42.35 to
23.06 ns and from 99.03 to 50.17 ns, respectively. These comparisons
use the previous snapshot. The chart's **Before** series uses `4605b8a`.

Both rexc variants recorded zero NFA visits and copies for hits at
all nine sizes on `greedy_tags`, `lazy_tags`, `split_tags`, `star`,
`optional` and `branch`. The ordered runner handles `choice_tags`,
`choice_periodic` and `equals_tags`.

## Short and periodic runs

Speedup is the geometric mean of the before/after time ratios for nine
capture workloads, each with a hit and a miss. Each row covers 18 medians
per size, including the alternating choice workload.

| Host and variant | 16 | 24 | 32 | 64 | 256 |
|---|---:|---:|---:|---:|---:|
| M3 Max static | 66.84× | 87.34× | 102.15× | 195.63× | 670.02× |
| M3 Max dynamic | 37.71× | 51.30× | 62.32× | 117.09× | 418.49× |
| i9-9880H static | 56.07× | 76.78× | 94.53× | 177.36× | 633.53× |
| i9-9880H dynamic | 21.13× | 30.19× | 36.29× | 72.77× | 262.80× |

At n = 16 through 256, all nine capture workloads rejected misses with
zero NFA visits and zero slot copies on both hosts. Dynamic medians ranged
from 6.4 to 11.3 ns on ARM64 and from 14.8 to 26.9 ns on Intel. The
required-byte scan is capped to limit extra work on hits. A long
`equals_tags` miss still visits 36 instructions.

At n = 65,536 the alternating choice hit went from 294,910 logical
capture-bank copies to 43. Dynamic time fell from 4.05 ms to 1.90 µs
on ARM64 and from 4.53 ms to 2.66 µs on Intel. This input repeats one
exact pair. Arbitrarily mixed text may still require per-byte simulation.
For the five capture-free repeat workloads, dynamic hits took
1.17–1.21 µs on ARM64 and 1.62–1.74 µs on Intel at this size.

For `cache_late`, the final class now locates the boundary of the run.
At n = 65,536 dynamic hits took 1.42 µs on ARM64 and 2.99 µs on Intel.
The unequal-width `cache_overflow` control still exhausts the lazy
cache. Both variants took 94 scalar DFA steps and resumed at the failed
transition at byte 65,369 on each host.

## Rebar control

Separate seven-round checks of `b1b879d` retained 50/50 dynamic and
17/17 static wins on each host. Relative to the `6316745` control run,
the geometric mean of per-workload times rose 0.6% for dynamic and
1.0% for static on ARM64. On Intel it fell 0.2% and 0.4%, respectively.
These small differences may reflect run-to-run variation. The main
Rebar leaderboard still shows the historical `2987a6c` run.

## Historical regression checks (350db57)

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

# Repetition and stress cases

The [stress suite](../../bench/pressure/README.md) compares seven engines
on 20 workloads at nine sizes. The `b1b879d` results include hits, misses
and capture checks on [ARM64](../benchmarks/pressure.csv) and
[x86-64](../benchmarks/x86-pressure.csv). Backreferences such as `\1` are
unsupported to preserve linear time for a single search with a fixed pattern.

## Stress paths

A [fixed history plan](../../include/rexc/detail/engine/history.hh) handles a greedy
single-byte class star followed by 6–64 mandatory byte classes without
captures. A terminal choice between two one-byte classes can share its
final position because both alternatives accept immediately. The compiler
recognizes this before building a potentially
exponential subset table. A full match checks the suffix at its only
possible offset, then validates the prefix. Search uses a Shift-And word
to track all live suffix lengths. It keeps the last hit reachable from
the earliest eligible start. Prefix matching uses the same traversal
with the start fixed.

If every suffix position except the last lies inside the repeated class,
and the last is disjoint, the first byte outside the class is the only
possible end of a match in that run. Checking the suffix there rules out
all later starts in that run on failure. A contiguous class can use SIMD
to find that boundary. A class missing one byte uses a byte search.

## Boolean verification

For a Boolean full match, the [DFA runner](../../include/rexc/detail/engine/run.hh)
samples the prefix and middle for a possible period of one to 16 bytes.
It can skip copies only after one complete period returns to the same
state. Each skipped byte is verified. NEON and AVX2 compare 128 bytes
at a time on uniform runs. Normal transitions handle any partial tail.

For example, the `split_tags` workload
at *n* = 64 contains 65 copies of `a` and a final `b`. The old 96-byte
cutoff made this input take a transition per byte while *n* = 256
qualified for skipping. Both sizes now use the verified prefix. The
[capture plan](captures.md#deriving-captures-from-a-full-match) allows this pattern to use the same Boolean check.

## Capture prechecks and runs

For a captured full match that would require the ordered runner, a
mandatory singleton after byte loops can reject inputs up to 512 bytes
with a byte search. Otherwise DFAs with at most 16 states first check
whether any state could accept after the last two input classes. If
the suffix does not rule out a match, inputs up to 64 bytes can also
use the Boolean matcher. The size limits bound extra work on hits.
An inconclusive check leaves capture extraction to the ordered runner.
The pending queues are written before use. Only visit stamps for actual
instructions are cleared, using full-width positions so jumps and large
subjects cannot wrap a narrow counter.

## Repeated input

For full matches with captures and at least eight bytes, the ordered runner
can advance across identical bytes or cycles up to 16 bytes. The pending instructions
must repeat in exactly the same order. Each new offset is either copied
from a fixed earlier slot or set to the current input position. If two
successive cycles increment exactly the same slots by the period and leave
all others unchanged, repeating the cycle preserves those increments.
For periodic input a snapshot keeps the previous cycle's ordered threads
and offsets. Comparing overlapping 32-byte windows verifies the actual
input. A partial final cycle goes through normal transitions.
The runner updates up to 64 live slots once for the rest of the run.
It still visits the boundary normally. Inputs without this regularity
keep per-byte execution. See the [stress protocol](../../bench/pressure/README.md).

Static lazy searches reuse the same cycle and offset checks as the native
backend. For a proven cycle of one to four byte classes they can skip an
exact repetition of the corresponding bytes. Both engines retain the ordered
frontier when recycling a full transition cache.

## Bounded repeats and anchored loops

For greedy finite bounds with more than 32 optional copies of a
non-nullable subexpression, all optional splits share a single exit.
Trying fewer identical copies after a skip would revisit the same paths.
The dynamic range retains the large program's thread banks between
increments. Match copies own their capture arrays independently.

If a fully anchored sequence consumes arbitrary bytes with one unbounded
class loop, the input length determines the loop length. Capture offsets
before and after it can be computed from either edge of the match.
This also handles empty groups at the end of the input.

# Iteration and captures

## Counting matches

Static and dynamic patterns in both alphabets share one
[range and iterator](../../include/rexc/detail/api/range.hh). Each iterator
owns its cursor and constructs its first match directly in place. The
engine can consume a buffered batch before the iterator computes the
next byte offset from the previous match. An empty match at the end is
reported once. An earlier empty match advances one byte before the scalar
engine skips UTF-8 continuation bytes. Byte patterns and mixed patterns
can start inside a scalar. Only the byte scanners keep a literal cursor.

`find_all(text).count()` can process multiple matches at once. For a
single byte predicate, the engine tests the 256-bit class bitmap in
parallel. Each input byte selects a bitmap byte with its high five bits
and a bit within that byte with its low three. NEON sums the matching
lanes. AVX2 and Wasm SIMD128 count the bits in a lane mask. The scalar
loop handles short tails and constant evaluation.

The dynamic byte engine adds the remaining offsets in one step when an
unconditional empty alternative must win through EOF. The dynamic Unicode
engine counts proven ASCII blocks in the single-scalar plan and asks the
ordered matcher to resolve ambiguous positions. Other plans can count
through the same iterator used by a range-based loop. Counting preserves
empty matches and the input mode's advancement rules.

## Extracting captures

Byte and Unicode matches share [capture storage](../../include/rexc/detail/api/capture_slots.hh).
The whole match and up to eight groups fit inline. Larger materialized results
own their slot array unless the byte matcher borrows a caller's `Captures`
buffer. Read borrowed groups before reusing the buffer.

The dynamic `find_all` range returns a match for each winning interval.
The bidirectional scanner, projected Unicode columns and single-scalar
plan can prove an interval independently of captures. These plans exclude
assertions that depend on surrounding input. A match retains the compiled
plan and borrows its interval. Reading group zero requires no extraction.
Each lookup of another group replays the full matcher on the interval.
A copied match needs no iterator scratch space or mutable shared cache.
Paths that require surrounding context compute captures on the original
input.
The [one-pass matcher](../../include/rexc/detail/engine/one_pass.hh) can use this
interval or explicit whole-input anchors for up to 32 groups and 256
instructions. It tests the preferred branch first. A failed speculative
walk falls back once to the ordered matcher. Empty cycles use the general
engine. For a lazy delimiter followed by a negated class and a fixed tail,
the last excluded byte bounds the earliest legal delimiter. Anchored
chains with disjoint exits and mandatory tags can use the
[tagged JIT](../../include/rexc/detail/jit/tagged.hh) with up to 32 groups.
Other programs retain ordered capture extraction. These passes preserve
the linear bound for an individual search with a fixed expression.

## Ordered scans

The [ordered scan](../../include/rexc/detail/scan/ordered_scan.hh) handles
selected nonempty searches with up to 256 instructions and 32 captures.
It filters starts by the first two bytes, keeps one register bank, and
records changes to captures only while an alternative is pending. A greedy
class can consume a full run when the next mandatory byte belongs to a
disjoint set. An epsilon cycle disables the plan. A stack limit of 128
entries and a budget of 128 steps plus 32 per input byte bound speculative
work. On exhaustion the original matcher starts from the original offset.
The Unicode variant uses ASCII predicates and falls back when a decision
needs a non-ASCII scalar.

For nonempty matches with 9–15 user captures, Unicode `find_all`
can build an [ASCII transition table](../../include/rexc/detail/unicode/ascii_tags.hh)
on first use. A subject shorter than 255 bytes leaves one byte value free
to mark unset offsets. Each transition records the capture boundaries
crossed before consuming its byte. Ordered alternatives share a bounded
stack of 64 pending branches. After 128 steps plus 32 per input byte, the
ordinary matcher resumes at the first unreported search position. This
keeps the work bounded even for ambiguous repetitions. Unsupported
assertions and oversized tables use the ordinary matcher directly.

## Deriving captures from a full match

The [span analysis](../../include/rexc/detail/engine/span.hh) runs at compile time
for static expressions and during `compile` for dynamic ones. It follows
the ordered NFA through each reachable DFA row. At every save it tracks
two possible coordinates for the boundary, measured from the start and
from the current end. Consuming a byte increments the second distance.
When paths merge, only coordinates that agree survive. A later save can
overwrite a boundary whose position was previously unknown.

For example, `([ab]+)([ab]+)` on a full match of length *m* captures
`[0, m - 1)` and `[m - 1, m)`. The first group takes every byte except
the one required by the second. The analysis obtains these offsets from
the priority of the transitions. It does not inspect the pattern text.

If every accepting path shares the same offsets, the Boolean verifier
(including native code when available) suffices. Otherwise a tagged DFA
can select offsets by the accepting row or by the row just before the
final byte. The latter retains a distinction that the last transition
can erase. An empty input uses its own result in that case. Each plan
distinguishes an absent capture from an empty span and materializes
views only after acceptance.

This analysis is bounded to eight groups, 64 instructions, 16 DFA rows,
16 byte classes, eight simultaneous threads and 192 transition checks.
A change in thread priority at a join, an unresolved boundary, an
unsupported assertion or a budget overrun leaves the ordered runner in
place. Prefix and search keep their own match-selection rules.

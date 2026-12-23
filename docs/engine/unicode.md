# Unicode matching

Unicode matching is the default. Static and dynamic compilers share
[the same checks](../../include/rexc/detail/unicode/utf8_lower.hh) for when a byte
program preserves Unicode semantics. They can dispatch nonempty UTF-8
literals to byte search because their encodings are self-synchronizing.
A simple positive range such as `[0-9]+` can use the same byte program.
Small non-ASCII ranges such as `[ぁ-ん]+` can expand to sequences of byte
classes. Empty alternatives, negation and Unicode word boundaries need
scalar-aware handling. Explicit `rexc::bytes` calls skip Unicode dispatch.

## UTF-8 lowering

[UTF-8 compilation](../../include/rexc/detail/unicode/utf8_lower.hh) splits scalar ranges
at length changes and base-64 carries, producing byte alternatives that cannot begin on continuation
bytes. Validation excludes overlong encodings, surrogate values and
out-of-range scalars. A literal range needs no Unicode property lookup.

## Dynamic scalar matching

For small branching patterns, [scalar columns](../../include/rexc/detail/unicode/scalar_rows.hh)
group code points that satisfy the same predicates. Uniform pages of 256
code points store one column ID. Other pages store an ID per code point.
The [tagged DFA](dfa.md#captures-in-dynamic-expressions) consumes those IDs
and keeps byte offsets for the original UTF-8 input. This works for full,
prefix and partial matches. Mixed byte and scalar expressions keep the
ordered matcher.

For `\pL\pM*` the number of matches equals the number of letters.
The trailing marks are optional and cannot consume another letter.
Only `count()` uses this shortcut. Range iteration returns each complete
span, including the marks.

For example, the classes in `\p{Han}+\p{Hiragana}{2,}` have disjoint
members. A [UTF-8 filter](../../include/rexc/detail/unicode/scalar_window.hh)
can look for two possible hiragana starts, then check the preceding
Han run. The matcher verifies the actual scalars before returning a span.

A [line counter](../../include/rexc/detail/unicode/scalar_prefix.hh) can
fuse the end of a greedy run with the next mandatory class when the two
classes are disjoint. Whitespace may include a newline. If failed starts
together inspect more than the input length, the general search takes over.

A [keyword table](../../include/rexc/detail/unicode/scalar_keywords.hh)
can also handle captured runs around a word, such as
`(\s*)\b(?:if|else|return)\b(\s*)`. Both runs must exclude every Unicode
word character. The compiler checks that all alternatives reach the same
exit. The matcher extends the first token in both directions, stopping at
the requested search offset on the left.

## Anchored captures

For `^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$`, the last two fields can be
read backwards. Neither field can absorb its separator. The
[field matcher](../../include/rexc/detail/unicode/scalar_gap.hh) verifies
that property for each variable-width field, including the path where
the optional group is absent. It reads the head forwards and validates
the intervening UTF-8 in blocks. The proof requires both absolute anchors.
When adjacent runs could split at several positions, the ordered matcher
keeps their priority.

## Static patterns

The [static Unicode matcher](../../include/rexc/detail/unicode/scalar_graph.hh) parses a
pattern during constant evaluation and stores its graph, capture names,
ASCII masks and flattened scalar intervals in fixed arrays. The static
and dynamic paths share the [ordered worklist](../../include/rexc/detail/engine/threads.hh).
Two banks carry active captures across input positions. For pure scalar
patterns, distinct singleton ASCII predicates cannot enqueue together.
The bank capacity therefore includes the largest multiplicity of one
ASCII literal plus every other consuming instruction. Mixed byte and
scalar expressions keep a full bank because suspended threads can
originate at different byte offsets.

For a small capture-free full match, the compiler can build a
[fixed DFA](../../include/rexc/detail/unicode/static_dfa.hh) with at most
48 rows and five scalar predicates. Disjoint predicates rule out impossible
columns. The table uses a pair of ASCII classes when adjacent ASCII
bytes are common. A sparse sample selects the same transitions one scalar
at a time. Larger patterns keep the ordered graph. For a
[sequence of runs](../../include/rexc/detail/unicode/static_sequence.hh),
a fixed-width left operand can establish a capture boundary even if the
following loop accepts the same characters.

Static Unicode searches can use a compile-time keyword table for literal
alternatives and a Shift-And mask for fixed sequences of up to 128 scalar
predicates. An exact repetition of one predicate uses a run counter.
The byte matcher tests 32-byte blocks with SIMD where available. The
Unicode matcher decodes a scalar and can advance over identical copies
of its encoding, bounded by the remaining count. A failed block comparison
returns to scalar decoding so mixed widths retain the same byte offsets.
Both matchers fall back to the general engine for captures inside a repeat.

Static searches can also reject a subject using a mandatory ASCII byte
and up to four following predicates. The compiler intersects mandatory
sets at alternatives. A loop body that can be skipped adds no constraint.
The byte matcher has separate paths for whole words, keyword dictionaries
and fixed literals between word runs. Other Unicode expressions use the
ordered worklist.

## Runtime patterns

The [runtime Unicode matcher](../../include/rexc/detail/unicode/scalar_plan.hh) reads interval
sets generated by [tools/unicode.cc](../../tools/unicode.cc) from ICU 76.1.
The generator checks the Unicode version. Consumers do not link ICU.
Each property points to pages of up to 64 intervals. A page stores
variable-length gaps and interval lengths. Only requested properties
are expanded. Each requested property is decoded once per process.
The byte-only header omits the tables. Case folding
checks both directions of the mapping. Decimal digits and whitespace
need no case expansion. Consecutive identical subtraction or intersection
operands can be skipped after verifying the complete operator and operand.
Scalar and byte matching share an ordered closure. Mixed expressions keep a
scalar thread in place in priority order while raw threads consume its
continuation bytes. If every match needs a raw byte in a range such as
`[\x80-\xff]`, the engine can reject an input that lacks such a byte.
On ARM64, a 64-byte block maximum answers that question for ranges
ending at `ff`. A block minimum works for ranges starting at zero.

A [homogeneous repeat](../../include/rexc/detail/unicode/scalar_run.hh) counts
scalars using ASCII masks and lazily initialized 256-codepoint bitmaps.
For a single scalar, AVX2 tests 64 bytes and NEON tests 32. A block
can be skipped only if every byte is ASCII and outside the class.
When an unbounded repeat accepts every supplementary scalar, a little-endian
machine can validate two four-byte sequences together. Each prefix must
lie between `F0 90` and `F4 8F`, and all six continuation bytes must have
the form `10xxxxxx`. A failed check resumes ordinary decoding at the first byte.
A rejected ASCII byte at the end of the minimum byte window excludes
every start in that window. For a four-byte scalar, the first three
bytes select 64 consecutive code points. If all 64 belong to the class,
a bounded run can check two more scalars together by comparing the
prefixes and validating both final continuation bytes.
A descending sequence of whole-run captures with the same predicate can
select the first fitting width from the count alone. Fixed
sequences can use a selective final byte and walk backwards by scalar.
When encoded widths and masked bytes are invariant, a SIMD filter tests
two offsets before checking each candidate against the original sets.

## Scalar filters

Fixed, capture-free sequences up to 64 scalars can instead use
[Shift-And](../../include/rexc/detail/unicode/scalar_mask.hh). A 32-byte ASCII test
allows direct lookup of the position mask for each byte in the block.
The same active bits survive a switch to scalar decoding. For alternatives
with a shared distance between UTF-8 continuation bytes, a
[scalar filter](../../include/rexc/detail/unicode/scalar_choices.hh) checks those
bytes together, then verifies the full sequence in branch order.
For a repeated class on both sides of a literal drawn from that class,
[interior search](../../include/rexc/detail/unicode/scalar_interior.hh) chooses a
rare pair inside the literal and expands the hit to its containing run.

A [scalar prefix](../../include/rexc/detail/unicode/scalar_prefix.hh) can use two
UTF-8 bytes from an internal literal after disjoint greedy runs. The
matcher verifies the literal and walks both runs backwards before
resuming ordered matching. The original input supplies word context.

For alternatives ending in a universal scalar, the
[single-scalar plan](../../include/rexc/detail/unicode/scalar_single.hh) records
which second characters could extend a higher-priority match. Its lazy
[index](../../include/rexc/detail/unicode/scalar_ids.hh) stores one class ID
per uniform block of 2,048 code points. Other blocks share identical
32-byte pages across the entire alphabet. For non-ASCII
runs, `count()` reuses the decoded lookahead as the next candidate.
The scanner checks ASCII in blocks and leaves the last byte for lookahead.
Uncertain positions go through the regular matcher. The iterator resolves
captures on demand. A fixed or bounded positive repeat of a single scalar
predicate can also retain just its bounds without expanding every copy.

## Capture chains

Start-anchored [capture chains](../../include/rexc/detail/unicode/scalar_chain.hh)
can write byte offsets in one forward pass. A greedy loop must end the
chain or exit into a mandatory disjoint predicate. The matcher tests the
first 2,048 scalars with bitmaps and uses intervals for higher values.
For an anchored chain starting with eight mandatory copies of a predicate,
an excluded ASCII delimiter in the first eight bytes proves failure. Each
scalar consumes at least one byte and an ASCII byte cannot occur inside
a multibyte encoding.

The compiler groups consecutive copies of a predicate with its greedy
loop, stopping at each capture or assertion. A singleton ASCII delimiter
can then be read directly. Two adjacent, fully populated bitmap pages
allow a run of two-byte UTF-8 characters to be checked by lead byte and
continuation bits alone. Ambiguous exits retain the ordered scalar matcher.

For short ASCII inputs, the [tagged scanner](../../include/rexc/detail/unicode/ascii_tags.hh)
records a mask of capture boundaries at each saved offset. Replay uses
one AVX2 register or two NEON registers. Later saves overwrite earlier
ones, so a repeated group keeps the last participating span.

## Keywords and word boundaries

For [padded keywords](../../include/rexc/detail/unicode/scalar_keywords.hh), the
dictionary finds a whole ASCII token with Unicode word boundaries.
If both captured padding classes exclude word characters, the matcher
can extend the token greedily in both directions without crossing the
search start or consuming another word.

For [whole Unicode words](../../include/rexc/detail/unicode/scalar_words.hh) bounded
by two word boundaries, a maximal run supplies both endpoints. The
minimum length counts scalars. The returned view retains byte offsets.
Where two adjacent UTF-8 lead bytes cover only word characters, the
scanner can check four two-byte encodings in a single 64-bit load.
It stops at the first different prefix or invalid continuation.
If each alternative captures a fixed number of scalars from the same
subset of the word class, the first branch of each width wins. A scalar
outside that subset but inside the word class invalidates the whole word.
For example, a leading digit prevents a Cyrillic-only branch from matching
the remainder of the same word.
ASCII-only inputs can use [word bit masks](../../include/rexc/detail/scan/word_runs.hh).
For a minimum of at least 16 scalars, the matcher can also process ASCII
blocks inside mixed input. Only the leading and trailing runs in a 16-byte
block containing a separator can extend into another block.

## Projected columns

Large scalar graphs with at most seven distinct non-ASCII predicates can
use [projected columns](../../include/rexc/detail/unicode/scalar_columns.hh). An ASCII
byte maps to itself. Each non-ASCII scalar maps to its exact predicate
membership mask. An offset map recovers the original byte spans. Unsupported
graphs and ill-formed input use the ordinary scalar matcher.

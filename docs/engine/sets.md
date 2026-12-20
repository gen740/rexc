# Dictionaries and alternatives

## All matching pattern IDs

`rexc::experimental::RegexSet` in `<rexc/experimental/engines.hh>` takes
a span of byte patterns. Its `matches(text)` returns each matching index
once in ascending order. For `aba`, the patterns `ab`, `ba`, `ab` return
`{0, 1, 2}`. Use one instance per worker.

The [set matcher](../../include/rexc/detail/experimental/regex_set.hh)
combines up to 65,535 instructions. Each accepting instruction identifies
one pattern. When the lazy cache fills, the current instructions continue
in a Thompson simulation without a second scan. This experimental API
reports IDs only.

If every pattern supplies a mandatory prefix, a
[prefix filter](../../include/rexc/detail/experimental/set_prefix.hh)
can skip blocks that contain no valid starts. A shared prefix can
lead to several IDs. The verifier retains every matching ID, including
duplicates and overlapping matches.

## Literal dictionaries

Large literal dictionaries use an [ordered trie](../../include/rexc/detail/scan/dictionary.hh).
For tries with at least 1,024 nodes and maximum depth 32, dense transitions
near the root replace failure links. A byte absent from the entire dictionary
rules out every candidate whose minimum-width window includes that byte.
The depth cap bounds the verification work per position. Deeper tries use
Aho-Corasick failure links. For matches ending at one position the longest
terminal suffix starts first.
Across positions the earliest start wins, with ties resolved by source order.
A [two-byte prefilter](../../include/rexc/detail/scan/scan_keys.hh) can group up to
64 distinct keys into eight SIMD buckets. If all entries share a prefix
of at least four bytes after masking ASCII case, the filter can pair the
first byte with a later byte of that prefix. The trie verifies all candidates
against the original bytes. Dense streams of three or more distinct keys
can disable the filter for the remainder of the search.
[Whole-word dictionaries](../../include/rexc/detail/scan/keywords.hh) check both
boundaries and record the winning group when a capture covers the token.

## Token recognition

For alternatives with one whole-token capture per branch, the
[token DFA](../../include/rexc/detail/engine/token_dfa.hh) uses disjoint byte ranges
in the same column whenever every predicate and word classification
agrees. The table is limited to 512 states and 128 byte classes plus EOF.
Transitions store the destination row offset alongside the state ID.
A transition can record a winning group and keep higher-priority paths
alive. Long unresolved partial matches and non-ASCII input in a projected
Unicode table return to ordinary search. States are built on demand under
a lock and published as immutable rows. The first search may build rows
that subsequent searches reuse. The reverse index of a bidirectional search
is also deferred until a forward hit needs start recovery.

## Large byte programs

Large byte programs can cache [entry closures](../../include/rexc/detail/scan/entry.hh)
for both word-boundary contexts. With at most 256 bytes left, a short
search tries those entries in priority order before allocating the full
thread banks. The probe records up to 64 deferred alternatives and 64
capture writes. It restores the write position when trying the next
alternative. Span-only iteration can skip tag writes. If either stack
fills or the probe reaches 2,048 instruction steps, the ordered matcher
restarts at the same search offset. The probe publishes no partial match.

## Fixed keys and branch filters

For capture-free alternatives with fixed keys, a bounded gap and a fixed
suffix, the [key verifier](../../include/rexc/detail/scan/key_choices.hh) can
handle every operation without building a DFA. Chained optional splits
and a shared exit normalize to the same greedy run. Each skip in a
shared run must lead to the same exit. The planner admits up to eight
branches with a combined work estimate of at most 2,048 byte checks
per candidate. For each bounded branch it charges the prefix length,
the optional run length and one suffix comparison for every possible
exit. Terminal class loops have no suffix to retry. Full matching tries
later alternatives when a preferred branch only matches a prefix.

[Branch filters](../../include/rexc/detail/scan/branch_filter.hh)
derive necessary byte pairs independently for up to four alternatives.
Search limits lookahead to 2 KiB per block and verifies ties in expression
order. Only a terminal class loop with no remaining checks can be consumed
greedily in this path.

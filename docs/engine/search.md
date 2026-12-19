# Search filters

Static and dynamic searches share these optimizations. They preserve source
order for alternatives and greedy repetition within a match.
The [SIMD configuration](../../include/rexc/detail/scan/simd.hh) selects the
available intrinsics for all scanners.

## Dynamic search results

- **Existence.** The byte compiler selects a `contains()` kernel once.
  A forward DFA can stop at the first accepting row. The general byte
  and Unicode worklists skip capture writes and carry no tag banks.
- **Ranges.** A required byte or a common branch prefix can reject a
  subject before `find_all()` creates an iterator. For anchored one-pass
  matches with 9–32 groups and fewer than 255 input bytes, the iterator
  stores byte offsets and constructs views on access. Longer subjects
  retain full-width positions. Both representations borrow the subject.
  For an anchored, fixed-width byte sequence ending in `\b`, the engine
  can check the final word boundary before filling any capture slots.
  A capture-free fixed suffix such as `\w$` has at most one match.
  The range can store that span directly, without retaining the regex.
  A nonempty window fixed at the start or a run fixed at the end also
  ends iteration after the first hit, even with captures.
- **Counts.** An anchored one-pass pattern can match at most once.
  Fixed Unicode sequences and bounded ordered scans advance by the
  previous match end without constructing a public `Match`. For a greedy
  alternative such as `a*b|a`, the counter remembers how far it looked
  for `b` and reuses that work across consecutive single-byte hits.

## Search plans

- **Search and captures.** The [matching engine](../../include/rexc/detail/engine/run.hh)
  uses an ordered Thompson NFA for general patterns. A
  [sequence scanner](../../include/rexc/detail/engine/sequence.hh) recognizes unambiguous
  byte loops and optional bytes. It records capture offsets directly and can
  search for a mandatory delimiter after disjoint runs. In `([ab]+)@([xy]+)`,
  the filter can step over the capture markers to find `@`. The verifier
  still records both groups at their original offsets. For `contains()`,
  a delimiter of up to eight literal bytes can prove a match by checking
  its neighbors if the remaining suffix accepts empty input without assertions.
  When the first byte and the following loop have different predicates,
  the verifier walks backward through the loop. The loop must exclude the
  first delimiter byte, so successive candidates inspect disjoint runs.
  On ARM64 the single-byte delimiter scanner skips empty 128-byte blocks with NEON. It keeps the
  end of a positive block and resumes locally after each candidate.
  For two greedy, capture-free class runs separated by one literal byte
  excluded from the first run, the iterator expands each confirmed
  delimiter directly to a span. It never rewinds past the previous match.
  If verification exceeds
  its work budget, it retries with the general matcher.
  At each input position, the general matcher keeps the
  highest-priority path reaching each instruction. Lazy quantifiers try the
  exit before the consuming branch. Greedy quantifiers do the reverse. For a fixed pattern, a
  single match or search takes linear time in the input length. Specialized
  [byte scans](../../include/rexc/detail/scan/scan.hh) support fixed-width sequences
  and [character class runs](../../include/rexc/detail/scan/scan_class.hh). Fixed paths can
  skip to a required literal byte. Literal alternatives with a shared final byte search for
  that byte first, then resolve matches by start position and source order.
  A shared initial uses a single-byte search. Two branches can share a
  SIMD scan for two or three required bytes. Folding bit 5 admits ASCII
  case variants. The verifier checks each candidate in source order,
  including punctuation that collides under this filter.
- **Counting matches.** On inputs up to 512 bytes, the dynamic
  [bidirectional DFA](../../include/rexc/detail/engine/bidirectional.hh)
  can count nonempty matches using only their end positions. Each end
  becomes the next search offset. Cache exhaustion or contention falls
  back to ordinary iteration. Span searches can also skip the reverse
  walk when the match ends at the earliest possible offset.
  For repeated counts on inputs up to 256 bytes, a bounded
  [counting DFA](../../include/rexc/detail/engine/count_dfa.hh) also handles
  line and word boundaries. It resolves assertions with the next byte or
  an explicit end marker. The first count skips this cache. Both DFAs
  store 32-bit row offsets so a cached transition needs no multiplication.
  For dictionaries and single Unicode predicates, `find_all(s).count()`
  counts hits inside the scanner. Range iteration still supplies a
  complete match, including captures, for each hit.
- **Static byte searches.** The [static search paths](../../include/rexc/detail/engine/static_paths.hh)
  expand small acyclic expressions into ordered branches. The compiler
  counts shared suffixes once per incoming path and limits expansion to
  32 operations. Each branch gets its own capture offsets. Unanchored
  searches use this path only on subjects of at most 64 bytes.
  For capture-free multiline patterns such as `(?m)^[a-z]{2,}$`, the
  dynamic engine scans LF-delimited lines when the repeated class excludes
  LF. Byte-mode dot accepts every byte within each line. Unicode checks
  scalar membership and counts code points. Empty lines, including the
  one after a final LF, are candidates when the minimum is zero.
  For `X*Y|Z` with complementary byte classes `Y` and `Z`, the
  iterator remembers how far the greedy branch scanned. After the
  last reachable `Y`, only single-byte `Z` matches are possible in
  that window. The next iteration can skip the failed search.
  For short anchored records with multiple captures, a bounded probe
  tracks alternative positions and capture changes on a local stack.
  It excludes nullable cycles and commits captures only on success.
  After 1,024 steps or 96 stack entries, the regular matcher takes over
  with the original input and untouched captures. Both budgets are
  independent of input length.

## Fixed windows and iteration

- [Fixed-width filters](../../include/rexc/detail/scan/scan_literal.hh) can compare two
  required bytes at a fixed distance. The scanner combines their equality
  masks and verifies surviving windows in order. Long paired scans check
  128 candidate starts on AVX2, 64 on NEON and 16 on SSSE3 and Wasm SIMD128.
  Shorter blocks handle the tail. Short windows keep the single-byte filter. If a
  fixed-width sequence has no mandatory literal and starts with a two-byte
  class such as `[Ss]`, the filter accepts either initial and then verifies
  the entire candidate. With two ASCII case pairs, the scanner folds
  the two streams before comparing them to their lowercase bytes.
  A nearby false hit on two outer bytes can activate a third SIMD
  comparison when the middle byte is also fixed. On x86, isolated
  leading bytes can use an aligned single-byte scan until hits cluster.
- [Capture-free iteration](../../include/rexc/detail/scan/direct_literal.hh) stores up to
  64 literal bytes for unanchored direct plans. These literals and standalone
  byte classes from the general compiler can update just the whole-match
  span during iteration. This also works for non-empty runs of a single
  class. The static run matcher uses a 256-entry membership table.
  AVX2 can retain lane membership across successive nonempty ASCII runs.
  For a two-byte set such as `[ac]` on 32–96 bytes, three vector loads
  suffice to distinguish zero, one and multiple hits. Overlapping loads
  count each position once.
  No named group lookup needs the compiled pattern
  in these results. A proven anchored miss skips the expression copy.
  The [literal cursor](../../include/rexc/detail/scan/scan_cursor.hh) retains
  exact three-byte match masks across iterator increments.
  When an unconditional empty alternative wins because the preferred
  branch no longer fits, the dynamic iterator counts down the remaining
  offsets, including EOF. It updates the view inline without calling the
  search engine again.
  For capitalized literals, AVX2 tests two required bytes at 64 starts.
  After a miss it aligns the first load and probes 128 starts per step.
  The iterator keeps the first nonempty 64-bit mask and verifies candidates
  in order. It resumes at the end of that half so it cannot lose later hits.
  For two disjoint runs before a literal and an optional mirror pair of runs
  after it, a 256-byte table distinguishes the classes during verification.
  The table shares storage with the dynamic suffix plan.
- [Fixed windows](../../include/rexc/detail/scan/window.hh) can also handle
  alternatives with identical widths and capture locations. A shared
  literal filter skips candidates and the DFA verifies the complete window.
  A leading start anchor restricts the check to offset zero.

## Delimiters and prefixes

- A capture-free word pattern such as `\b\w+ed\b` can determine both
  endpoints from the suffix and its surrounding word bytes. The compiler
  checks for a complete [edge scan](../../include/rexc/detail/scan/edge_scan.hh)
  before analyzing the rest of the graph.
- [Delimited runs](../../include/rexc/detail/scan/delimited.hh) recognize repeated
  classes around one required byte and a separate shape with a literal
  delimiter, overlapping body classes and optional fields. They require
  unambiguous boundaries and do not handle captures. For `A+ x B+ y B+`,
  a literal `x` outside both classes fixes the split. When `y` belongs to
  `B`, the scanner checks for it in the interior of the maximal body run.
- [Prefix scanning](../../include/rexc/detail/scan/scan_alternatives.hh) handles literal
  alternatives with or without a shared greedy, non-empty class run. AVX2 and NEON compare
  two eligible prefixes at even and odd offsets in parallel. For three to eight
  branches with different initials and at least two literal bytes each,
  a Teddy-style filter intersects four nibble lookups per lane. One bit
  represents each branch. The scanner checks candidate positions from left
  to right and verifies full words in source order, including any required
  class run. When every initial is an ASCII capital, the scanner can
  reject blocks by testing bit 5. Initials in a band of 16 byte values
  also allow a two-vector check before the full prefix lookup.
  Constant evaluation, short tails and ineligible sets retain
  the first-byte scan when no simpler plan applies. A standalone
  byte class can also skip blocks with no matching ASCII bytes. Bytes outside
  ASCII force scalar verification.
- A literal beginning with a two-byte period can use one aligned four-byte
  probe per four starts. For an uppercase initial, a sparse scan first
  checks the initial and verifies candidates in place. After eight probes
  plus one per 512 bytes scanned, dense input switches to the aligned
  filter at the next untested position. Both strategies verify the full
  literal before reporting a match.

## Suffixes and anchors

- [Suffix scanning](../../include/rexc/detail/scan/suffix.hh) handles a class repeated
  one or more times followed by a literal from that class. It finds the
  earliest eligible run and uses its last matching suffix. For eligible
  three-byte suffixes, SIMD checks three streams and the iterator reuses
  the remaining positions. A forward pass inside that run resolves
  overlapping suffixes in greedy order. For a bounded
  optional run between disjoint delimiters, it checks the right delimiter
  and walks left no farther than the repeat limit. A single required class
  before the closing delimiter can also use this check when it is a subset
  of the repeated class.
- [End-anchored runs](../../include/rexc/detail/engine/sequence.hh) recognize a fixed
  prefix followed by a captured, repeated choice of two single-byte classes
  and the end anchor. The last prefix byte must be disjoint from the loop.
  This lets the matcher walk backward once to align the prefix. The capture
  holds the last iteration and remains unmatched after zero iterations.

## Repeated classes and fixed choices

A dynamic repetition of one byte predicate with positive finite bounds
stores the bounds and a membership table directly. The compiler checks
the same instruction budget that expansion would require. For a search,
a failed byte in the minimum-width window rules out every start up to and
including that byte. Wide windows can check ASCII blocks with SIMD.
For a run of records such as `(?:[A-Z][a-z]+[ ]*){2,10}`, pairwise
disjoint fields make each new record start unambiguous.

The [fixed pair scanner](../../include/rexc/detail/scan/fixed_pair.hh) visits spans
for two equal-width branches without captures. Two-byte branches use
one bit per alternative in a pair of membership masks. For longer branches,
four mandatory literal positions on each side select candidate lanes.
The scanner verifies the complete branch and carries the end of the last
match into the next vector, including when a match crosses a block boundary.

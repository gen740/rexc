# Search filters

Static and dynamic searches share these optimizations. They preserve source
order for alternatives and greedy repetition within a match.
The [SIMD configuration](../../include/rexc/detail/scan/simd.hh) selects the
available intrinsics for all scanners.

## How a byte search chooses a path

The [planner](../../include/rexc/detail/compiler/planner.hh) selects byte
entry points once. The [search policy](../../include/rexc/detail/compiler/routes.hh)
then uses the input length and start offset to choose among legal steps.
For example, a whole-input filter can start at offset zero. A resumed
search needs a restartable filter. [Trace a search](../api.md#inspect-a-search)
to see the path taken for a particular input.

Three rules make these decisions testable independently of speed.

1. **Keep the earliest match.** If the reference search from `i` finds a
   match at `m`, the [candidate](../../include/rexc/detail/engine/candidate.hh)
   must return a position in `[i, m]`. A candidate still needs verification.
2. **Resume safely.** After a failed trial at `q`, advance strictly past
   `q` without crossing `m`. In `a+b+H!`, every start inside the same run
   of `a` reaches the same delimiter. If the suffix fails, all those starts
   can be skipped. The sequence walker and tagged JIT share this rule.
3. **Preserve the result.** The selected path must agree with ordered
   Thompson threads on the match and every capture offset. An absent group
   differs from a group that matched zero bytes. A span-only witness path
   excludes captures and assertions before considering its size threshold.

[Route tests](../../tests/routes.cc) check the skip rules over a bounded
alphabet and compare traced and ordinary calls. The
[byte differential tests](../../tests/byte_edges.cc) compare optimized
matches with ordered threads. These checks do not establish a general proof.

## Dynamic search results

- **Existence.** The byte compiler selects a `contains()` kernel once.
  A forward DFA can stop at the first accepting row. The general byte
  and Unicode worklists skip capture writes and carry no tag banks.
  For a pattern such as `([a-z]+)://([^ /]+)(/[^ ]*)?`, a separator
  and its required neighbors can prove a match exists. The optional
  trailer can be empty. Only the ordered matcher decides which bytes
  belong to each capture.
- **Ranges.** A required byte or a common branch prefix can reject a
  subject before `find_all()` creates an iterator. For a leading run
  anchored to the start of the subject, the planner can check the last
  byte first if every accepting path requires the same literal immediately
  before the absolute end of the subject. For anchored one-pass
  matches with 9–32 groups and fewer than 255 input bytes, the iterator
  stores byte offsets and constructs views on access. Longer subjects
  retain full-width positions. Both representations borrow the subject.
  For an anchored, fixed-width byte sequence ending in `\b`, the engine
  checks the boundary and the last field's final byte before filling
  capture slots.
  A capture-free fixed suffix such as `\w$` has at most one match.
  The range can store that span directly, without retaining the regex.
  On short inputs, SIMD masks can prove a unique match for a single
  byte or three literal bytes. For a longer literal, a unique final byte
  identifies one window to check in full. Overlapping loads share one bit
  per start. Multiple candidates go through the ordered scanner.
  A nonempty window fixed at the start or a run fixed at the end also
  ends iteration after the first hit, even with captures.
- **Counts.** An anchored one-pass pattern can match at most once.
  Fixed Unicode sequences and bounded ordered scans advance by the
  previous match end without constructing a public `Match`. For fixed
  sequences without assertions, the [counter](../../include/rexc/detail/api/range.hh)
  can verify adjacent copies in batches of 1, 2, 4 and so on. A shorter
  final batch includes only whole copies. If any byte differs, the scanner
  resumes at the start of that batch. For a greedy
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
  skip to a required literal byte. A shared final byte can guide a suffix
  scan. When both endpoints are common, a small list can instead test
  the first byte and an interior byte that distinguishes the alternatives.
  Short fixed-width dictionaries can check both endpoints and compare the
  common prefix once before entering the trie at its first fork. If only
  the last byte varies, a prefix and an exact byte class suffice.
  For larger [dictionaries](../../include/rexc/detail/scan/dictionary.hh),
  a byte outside the alphabet rules out every word spanning it. The next
  window reuses the alphabet checks after that byte and verifies the
  candidate in the trie.
  Two branches can share a SIMD scan for two or three required bytes.
  Folding bit 5 admits ASCII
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
  For a long literal, the first possible start can also prove a single
  match. If the bytes there match and there is room for less than two
  copies, no later non-overlapping match can fit. A failed comparison
  leaves the full input available to the normal scanner.
  The [literal cursor](../../include/rexc/detail/scan/scan_cursor.hh) retains
  exact three-byte match masks across iterator increments. On NEON,
  each 64-bit mask covers 64 possible starts.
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
- [Whole-word alternatives](../../include/rexc/detail/scan/keywords.hh)
  reuse the byte iterator's cursor on NEON and AVX2. A 32-bit mask identifies
  runs of word bytes. If a word crosses the block boundary, the iterator
  reads to its end before looking it up in the dictionary. In Unicode mode,
  a non-ASCII neighbor requires a boundary check. For example, `\bif\b`
  matches in `🦊if` but fails in `猫if`.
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
- [Prefix scanning](../../include/rexc/detail/scan/scan_alternatives.hh) can
  expand nested literal choices in source order. A split after a prefix
  must fit within eight words and 256 literal bytes. If any branch fails
  these checks, the planner discards the entire expansion. A shared
  initial needs only one AVX2 comparison per vector. The scanner can also
  verify a greedy, non-empty class run after each alternative.
  AVX2 and NEON compare two eligible prefixes in parallel. For three to eight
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

- [Fixed-width scans](../../include/rexc/detail/scan/fixed_mask.hh) skip
  rejected tails only as far as the preceding predicates allow. In
  `[ax][a-c]{3}x`, a rejected `x` can become the next head, so the scanner
  advances four positions. With `[ab]` as the head it can advance five.
  The scanner checks four gaps together. A partial batch resumes at the last
  proven rejection. In UTF-8 text, only a known invalid ASCII predecessor
  rules out another copy of the same pair.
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

After a greedy match such as `[a-z]+`, the next byte must be outside the
class. The dynamic byte iterator skips that separator and reuses the
remaining membership bits on NEON and AVX2. A run that reaches the end
of a block stays open until the first nonmember or the end of the input.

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

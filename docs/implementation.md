# Engine and memory use

Unicode matching is the default. Static and dynamic compilers share
[the same checks](../include/rexc/detail/unicode/utf8_lower.hh) for when a byte
program preserves Unicode semantics. They can dispatch nonempty UTF-8
literals to byte search because their encodings are self-synchronizing.
A simple positive range such as `[0-9]+` can use the same byte program.
Small non-ASCII ranges such as `[ぁ-ん]+` can expand to sequences of byte
classes. Empty alternatives, negation and Unicode word boundaries need
scalar-aware handling. Explicit `rexc::bytes` calls skip Unicode dispatch.

## Byte plans

Static and dynamic patterns share [syntax handling](../include/rexc/detail/compiler/compiler.hh).
Both use the same [program representation](../include/rexc/detail/compiler/program.hh).
The [static plan](../include/rexc/detail/compiler/static_plan.hh) uses C++20 constant
evaluation to build the program once per pattern in a translation unit.
A bounded intermediate holds the result after the compiler's temporary vectors
are destroyed. The compiler writes DFA transitions directly into that storage.
For patterns without word boundaries, each active byte instruction adds its
destination only to the classes it accepts. Patterns with word boundaries
use the runtime compiler's per-class traversal to account for left and right
context. Only the used entries go into the final arrays. The
[runtime plan](../include/rexc/detail/compiler/compiled.hh) owns the compiled program, search filters and native code.

- **Static fallback.** The compiler limits both the number of eager DFA
  states and the work spent on their character classes and active instructions.
  When either budget runs out, the ordered Thompson program remains available.
  The same path handles multiline anchors and programs above 256 instructions
  or 32 captures. Each consuming instruction enqueues at most once at a
  given position. All threads see the same input byte. For large programs
  the compiler can therefore size the capture banks using the maximum
  overlap of byte classes. Both banks together use four offsets per thread
  per group, including group zero. See [compilation limits](api.md#compilation-limits).
- **Static search at runtime.** The [static search plans](../include/rexc/detail/engine/static_search.hh)
  specialize the frozen byte graph. For large alternatives of literals,
  the first byte selects an ordered list of possible branches. A branch
  may have a whole-word capture or a final greedy repeated byte. Alternatives
  of fixed runs over the same class use a table from available length to
  the first eligible branch. Both plans preserve source priority even when
  a shorter branch precedes a longer one.
- **Anchors and alternatives.** An end anchor after a leading class loop
  and a fixed suffix allows verification from the end. A fixed anchored
  prefix followed by a greedy class can use a direct literal comparison.
  Static and dynamic searches share the [branch filters](../include/rexc/detail/scan/branch_filter.hh)
  and [bounded prefix scanner](../include/rexc/detail/scan/choice_window.hh).
  Constant evaluation can fall back to the ordered program for plans that
  use SIMD or runtime library calls.
- **Empty alternatives.** When the final choice at the root is an
  unconditional empty branch and the preferred branch needs more bytes
  than remain, search and prefix return the empty match immediately.
  The minimum width is derived during lowering. Full matches retain
  their end-of-input requirement.
- **Static suffix search.** In an acyclic graph the compiler counts bytes
  outside `0x80..0xbf` on each path. When all paths have the same count,
  start with such a byte and end with a narrow set of such bytes, a reverse
  scan from each candidate identifies its only possible start. Ordered
  threads still verify every selected start and produce the captures.
  A singleton suffix uses a byte search. The graph size bounds the reverse
  scan even on malformed input. For a fixed pattern this keeps the work
  linear in input length.
- **Static UTF-8 lowering.** A fixed buffer holds the expanded byte expression
  during constant evaluation. This avoids expanding the pattern twice.
  Only the runtime adapter builds a map back to source offsets.
- **Full-match tests.** `test` uses a DFA with a transition table compressed
  by character class. For word boundaries the DFA remembers whether the
  previous byte was a word character. It resolves assertions using that bit
  and the next byte, treating both input edges as non-word context. For short, fixed-width static patterns, the compiler
  precomputes byte tests and capture positions. Straight-line patterns
  consuming 1–32 bytes use the direct verifier for every operation and
  omit the unused DFA table. For a leading byte class
  followed by a repeated ASCII class, NEON, SSSE3 and Wasm SIMD128 paths validate 16
  bytes at a time with two nibble lookups. Define `REXC_DISABLE_SIMD` to
  disable this specialization.
- **Anchored static captures.** A required start anchor rules out any
  second result. Acyclic programs that require the end anchor can reject
  inputs longer than the total number of consuming instructions. For an
  anchored sequence of unrestricted bytes with a single unbounded loop,
  the input length determines every capture boundary. The static and
  dynamic engines share this [span calculation](../include/rexc/detail/engine/span.hh)
  and a [field scanner](../include/rexc/detail/engine/chain.hh) for deterministic
  repetitions. A field may end at a required disjoint delimiter. Ambiguous
  boundaries retain the ordered matching path.
- **Direct compilation.** For simple dynamic patterns, a bounded
  [parser](../include/rexc/detail/engine/direct.hh) tracks open groups on the stack
  and skips the syntax tree, NFA and DFA. It accepts fixed sequences of up
  to 64 bytes made of literals, contiguous byte ranges, exact byte repeats,
  optional outer anchors and up to eight captures. It also handles a single
  contiguous class with `+` or `*`. The source limit for this optimization
  is 120 bytes. Other patterns use the general compiler.
- **Large programs.** The parser groups long runs of literal bytes and
  balances long dynamic concatenations and alternatives. Raw literals of
  256 bytes or more use a Knuth–Morris–Pratt prefix table. Other dynamic
  patterns above 256 instructions or 2,048 DFA states use the
  [large-program matcher](../include/rexc/detail/engine/large.hh). It checks
  straight paths directly and runs branching paths with an explicit
  worklist. Each instruction enters the closure at most once per position.
- **JIT.** On macOS and Linux with little-endian
  [AArch64](../include/rexc/detail/jit/jit_arm64.hh) or
  [x86-64](../include/rexc/detail/jit/jit_x86.hh), emitters patch local branches
  before publishing an image. Direct plans use stack storage. General DFA
  compilation uses a temporary heap buffer. The
  [shared code slab](../include/rexc/detail/jit/jit.hh) reserves 16 MiB of
  virtual address space on first use. Each image can use up to 16 KiB.
  Padding in its slot contains trap instructions. The last owner of an
  image returns its slot to the slab. The mapping stays reserved.
- **Write protection.** On supported Apple silicon Macs, `MAP_JIT` and
  `pthread_jit_write_protect_np` allow 64-byte slots. Only the publishing
  thread switches to write mode. Hardened apps need the appropriate
  entitlement. If the app uses Apple's JIT write allowlist, define
  `REXC_DISABLE_MAP_JIT` or use the portable backend.
  See [Apple’s JIT guidance](https://developer.apple.com/documentation/apple-silicon/porting-just-in-time-compilers-to-apple-silicon).
  Other configurations use whole OS pages per allocation and switch each
  slot from writable to executable before publishing it. A live page
  never changes permissions to accommodate another image.
- **Dispatch.** `re->jit_status() == rexc::JitStatus::ready` reports whether native code is available.
  `rexc::diagnostics::code_size(*re)` reports emitted bytes, or zero without a JIT image.
  Fixed-width searches filter candidates before invoking the native check.
  Fixed-width captures use precomputed offsets. For deterministic sequences
  with disjoint loop exits and up to eight captures, a native verifier
  writes offsets directly into each call's private capture bank. The
  same verifier handles full matches, prefixes and search candidates,
  including iteration. Failed attempts report bytes consumed. On budget
  exhaustion the matcher continues at the first untried start.
  Specialized scans can take precedence
  over native code. If a mapping is unavailable or the image exceeds capacity,
  matching uses the portable range checks or DFA. Disable code generation with
  `rexc::compile(pattern, rexc::no_jit)` per pattern or
  `-DREXC_ENABLE_JIT=OFF` in CMake or the `REXC_DISABLE_JIT` macro.
- **Search and captures.** The [matching engine](../include/rexc/detail/engine/run.hh)
  uses an ordered Thompson NFA for general patterns. A
  [sequence scanner](../include/rexc/detail/engine/sequence.hh) recognizes unambiguous
  byte loops and optional bytes. It records capture offsets directly and can
  search for a mandatory delimiter after disjoint runs. For `contains()`,
  a delimiter of up to eight literal bytes can prove a match by checking
  its neighbors if the remaining suffix accepts empty input without assertions.
  When the first byte and the following loop have different predicates,
  the verifier walks backward through the loop. The loop must exclude the
  first delimiter byte, so successive candidates inspect disjoint runs.
  On ARM64 the single-byte delimiter scanner skips empty 128-byte blocks with NEON. It keeps the
  end of a positive block and resumes locally after each candidate.
  If verification exceeds
  its work budget, it retries with the general matcher.
  At each input position, the general matcher keeps the
  highest-priority path reaching each instruction. Lazy quantifiers try the
  exit before the consuming branch. Greedy quantifiers do the reverse. For a fixed pattern, a
  single match or search takes linear time in the input length. Specialized
  [byte scans](../include/rexc/detail/scan/scan.hh) support fixed-width sequences
  and [character class runs](../include/rexc/detail/scan/scan_class.hh). Fixed paths can
  skip to a required literal byte. Literal alternatives with a shared final byte search for
  that byte first, then resolve matches by start position and source order.
  Otherwise a shared initial uses a single-byte search. Two branches with
  distinct initials use a vector scan for either byte.
- **Static byte searches.** The [static search paths](../include/rexc/detail/engine/static_paths.hh)
  expand small acyclic expressions into ordered branches. The compiler
  counts shared suffixes once per incoming path and limits expansion to
  32 operations. Each branch gets its own capture offsets. Unanchored
  searches use this path only on subjects of at most 64 bytes.
  Whole-line repetitions that accept every byte except LF use direct
  newline searches, preserving empty lines and carriage returns.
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
- **Allocation.** Static matching requires no heap allocation. After compilation,
  dynamic results store up to eight capture groups inline. The dynamic
  Thompson runner keeps 512 words of capture scratch on the stack
  (4 KiB on 64-bit systems). Apple Clang on ARM64 at `-O3 -fstack-usage`
  reported 4,576 bytes for the simulation wrapper and 4,272 bytes for
  the separate execution frame. The old combined frame used 78,016 bytes.
  These figures exclude other callees such as the lazy cache. Larger banks
  and large-program worklists use heap storage. With nine or more groups, ordinary matches and
  `find_all` also use heap storage for results. For repeated
  searches, declare `rexc::Captures caps;` outside the loop and call
  `re->search(text, caps)` to reuse the storage. **Consume each result
  before reusing or destroying `caps`.**

## Search plans

Static and dynamic searches share these optimizations. They preserve source
order for alternatives and greedy repetition within a match.
The [SIMD configuration](../include/rexc/detail/scan/simd.hh) selects the
available intrinsics for all scanners.

- [Fixed-width filters](../include/rexc/detail/scan/scan_literal.hh) can compare two
  required bytes at a fixed distance. The scanner combines their equality
  masks and verifies surviving windows in order. Long paired scans check 64 candidate
  starts on AVX2 and NEON, or 16 on SSSE3 and Wasm SIMD128. The tail uses
  scalar comparisons. Short windows keep the single-byte filter. If a
  fixed-width sequence has no mandatory literal and starts with a two-byte
  class such as `[Ss]`, the filter accepts either initial and then verifies
  the entire candidate. With two ASCII case pairs, the scanner folds
  the two streams before comparing them to their lowercase bytes.
  A nearby false hit on two outer bytes can activate a third SIMD
  comparison when the middle byte is also fixed. On x86, isolated
  leading bytes stay on the library byte search until hits cluster.
- [Capture-free iteration](../include/rexc/detail/compiler/compiled.hh) stores up to
  64 literal bytes for unanchored direct plans. These literals and standalone
  byte classes from the general compiler can update just the whole-match
  span during iteration. This also works for non-empty runs of a single
  class. The static run matcher uses a 256-entry membership table.
  AVX2 can retain lane membership across successive nonempty ASCII runs.
  No named group lookup needs the compiled pattern
  in these results. A proven anchored miss skips the expression copy.
  The [literal cursor](../include/rexc/detail/scan/scan_cursor.hh) retains
  exact three-byte match masks across iterator increments.
  When an unconditional empty alternative wins because the preferred
  branch no longer fits, the dynamic iterator counts down the remaining
  offsets, including EOF. It updates the view inline without calling the
  search engine again.
  AVX2 can also keep a 64-bit mask of candidate starts for capitalized
  literals. Each candidate still needs verification of the remaining bytes.
  For two disjoint runs before a literal and an optional mirror pair of runs
  after it, a 256-byte table distinguishes the classes during verification.
  The table shares storage with the dynamic suffix plan.
- [Fixed windows](../include/rexc/detail/scan/window.hh) can also handle
  alternatives with identical widths and capture locations. A shared
  literal filter skips candidates and the DFA verifies the complete window.
  A leading start anchor restricts the check to offset zero.
- [Delimited runs](../include/rexc/detail/scan/delimited.hh) recognize repeated
  classes around one required byte and a separate shape with a literal
  delimiter, overlapping body classes and optional fields. They require
  unambiguous boundaries and do not handle captures. For `A+ x B+ y B+`,
  a literal `x` outside both classes fixes the split. When `y` belongs to
  `B`, the scanner checks for it in the interior of the maximal body run.
- [Prefix scanning](../include/rexc/detail/scan/scan_alternatives.hh) handles literal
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
- [Suffix scanning](../include/rexc/detail/scan/suffix.hh) handles a class repeated
  one or more times followed by a literal from that class. It finds the
  earliest eligible run and uses its last matching suffix. For eligible
  three-byte suffixes, SIMD checks three streams and the iterator reuses
  the remaining positions. A forward pass inside that run resolves
  overlapping suffixes in greedy order. For a bounded
  optional run between disjoint delimiters, it checks the right delimiter
  and walks left no farther than the repeat limit. A single required class
  before the closing delimiter can also use this check when it is a subset
  of the repeated class.
- [End-anchored runs](../include/rexc/detail/engine/sequence.hh) recognize a fixed
  prefix followed by a captured, repeated choice of two single-byte classes
  and the end anchor. The last prefix byte must be disjoint from the loop.
  This lets the matcher walk backward once to align the prefix. The capture
  holds the last iteration and remains unmatched after zero iterations.
- [Lazy DFA search](../include/rexc/detail/engine/lazy.hh) builds transitions for
  ordered sets of instructions as new byte classes appear. Each transition
  records the source of every surviving start offset. An accepting path
  suppresses new starts and lower-priority paths while higher-priority
  paths continue. When only a fresh start remains and it accepts one or
  two bytes, the scanner skips directly to the next possible start.
  It can also skip over bytes outside a narrow contiguous union of initial
  classes. If all branches must consume one to four bytes in this range
  and then the same byte outside it, the scanner finds that delimiter and
  backs up over the bounded prefix. The proof uses at most 64 instruction
  visits. An inconclusive proof leaves the ordinary start filter in place.
  A skip invalidates older starts and resets their offsets.

The compact `LazySearch` transition cache is local to a single runtime search.
It holds up to 48 states, 32 instructions per state,
64 byte classes and 256 transitions. Each edge stores its destination and
the offset of the destination row, so cached transitions use addition for
the column lookup. The cache and offset banks occupy
about 18 KiB of stack on a 64-bit build. A 128-slot hash index locates
candidate states. The matcher checks the full ordered instruction list
and acceptance flag before reusing an entry. Each search in `find_all` starts
with a fresh cache. Its setup cost can outweigh reuse on dense matches.

Eligible capture-free searches with at least 512 bytes remaining can use
this cache when other scanners do not apply. A separate dynamic plan can handle captures and short inputs. Rows use the actual alphabet
width. On a cache miss with no free states or transitions, the matcher
rebuilds just the initial state and the current ordered frontier. It keeps
the start offsets and any pending acceptance, then consumes the same byte.
An unsupported instruction or a frontier wider than 32 instructions
transfers control to the Thompson runner at that position. If even the
initial closure cannot fit, search starts at the requested offset.

The [edge scanner](../include/rexc/detail/scan/edge_scan.hh) can avoid repeated
work across iterator increments for an ordered choice of the form
`C*D|E`, where each letter stands for a byte class. It records the last
eligible exit through `D` and the first position beyond the run it inspected.
Until that position, later starts after the last exit can only match `E`.
The cursor belongs to the iterator, so concurrent searches stay independent.

### Dynamic planning

Byte and Unicode programs share graph facts, mandatory witnesses and
selection of keyword, token and ordered engines. The Unicode planner projects
predicates onto ASCII only where a scalar fallback remains available. Byte
width and adjacent-byte proofs apply only to byte programs.

Capture-free byte scans select one of five families. Literal, class,
multi-literal, anchored and direct scans retain their specialized kernels.
The same dispatch handles existence checks, spans and capture results.
A range keeps its own SIMD cursor so it can consume pending candidates
without restarting the filter.

The [planner](../include/rexc/detail/compiler/planner.hh) separates three decisions.

1. After byte lowering, `Analysis` walks the instruction edges once to record
   splits, cycles, anchors and mandatory exits. For compact captures it
   can walk unique predecessors through tag saves to prove a final byte
   pair. Acyclic expressions anchored at both ends have a safe upper
   bound given by the total number of byte instructions.
2. A shared prefix can advance the candidate position. A mandatory
   interior byte or suffix can reject a subject, but cannot generally
   establish a start position. The prefilter preserves that distinction.
3. `SearchEngine` holds one active search strategy in a variant.
   The planner considers which operations a verifier covers, branching
   cost and whether determinization produced a table. Full-match code,
   capture extraction and the fallback program can coexist with a
   search strategy. A failed speculative plan leaves the fallback available.

Direct predicates and literal lists can finish before lowering. Compact
literal lists and the dictionary trie share a strict syntax check.
A compact list can verify the whole input directly, trying later branches
if a shorter prefix wins the search. Pairs retain a separate batch scan.

### Repeated classes and fixed choices

A dynamic repetition of one byte predicate with positive finite bounds
stores the bounds and a membership table directly. The compiler checks
the same instruction budget that expansion would require. For a search,
a failed byte in the minimum-width window rules out every start up to and
including that byte. Wide windows can check ASCII blocks with SIMD.
For a run of records such as `(?:[A-Z][a-z]+[ ]*){2,10}`, pairwise
disjoint fields make each new record start unambiguous.

The [fixed pair scanner](../include/rexc/detail/scan/fixed_pair.hh) visits spans
for two equal-width branches without captures. Two-byte branches use
one bit per alternative in a pair of membership masks. For longer branches,
four mandatory literal positions on each side select candidate lanes.
The scanner verifies the complete branch and carries the end of the last
match into the next vector, including when a match crosses a block boundary.

### Bidirectional span search

The dynamic byte engine can use [two lazy DFAs](../include/rexc/detail/engine/bidirectional.hh)
on non-empty programs outside the compact graph budget. Compact captured
programs also qualify when the eager table is absent, a lazy loop is
present, or the estimated branching cost is high. Two alternatives with
fixed three-byte prefixes can qualify without captures. A proven prefix
or a complete direct verifier takes precedence. There is no minimum subject length beyond the pattern's
minimum width. Context-dependent assertions keep the original input and
matcher. A plain start assertion reachable only after consuming a byte is
a dead path.

For eligible assertion-free programs with no user captures, the byte engine
defers construction of the two search automata until the first search.
A once flag publishes the plan to all readers. The cold search pays for
this setup and for populating any previously unseen transitions.

For large graphs with boundary assertions and a reusable entry closure,
[frontier filtering](../include/rexc/detail/engine/frontier.hh) can accelerate
iteration. Each iterator owns its transition cache. A state records
the active program counters and the preceding word or newline context.
A transition that kills every older path advances the earliest possible
start. On possible acceptance, the ordered verifier resumes at that start
on the original input. At most 32,766 states and 1,048,576 frontier entries
are cached. Excess states are stepped directly and can rejoin a cached
state. The filter never decides capture priority.

The forward machine ignores saves and preserves branch order. An acceptance
blocks new starts and discards lower-priority threads. The surviving threads
can still replace that end. From the final end, the reverse machine follows
incoming edges to find the earliest compatible start. A run of identical
bytes can skip repeated transitions only when the state, including its
acceptance flags, stays the same. Both machines share byte equivalence
classes. Each direction stores at most 8,191 states and 1,048,576 frontier
entries. Cache construction allocates on demand. An atomic flag lets one
reader update the tables. Concurrent and reentrant readers can immediately
use the ordinary matcher. A cache limit also returns control to that matcher
at the current search offset.

An [internal literal filter](../include/rexc/detail/scan/inner_literal.hh) samples
up to 64 single bytes or fixed-distance pairs on one path. It intersects
constraints at every choice, ignoring optional loop bodies. Only a proof
across all paths permits a skip. For example, a scheme may be optional in
a URL expression even when a dot is mandatory. After a SIMD scan, the
filter backs up over a conservative alphabet of possible prefixes. One
forward search covers all remaining candidates. This avoids restarting a
long verification at each false hit.

When every cycle consumes one byte from a known class, the number of
bytes outside the union of those classes is bounded by the number of byte
instructions. The [inner literal filter](../include/rexc/detail/scan/inner_literal.hh)
uses that bound on either side of a mandatory pair to find candidate windows.
It merges overlaps before searching so greedy matches and branch priority
survive. Unbounded runs inside a window can include arbitrary amounts of
whitespace. Position assertions disable this partition. If computing the
bounds costs more than one input pass, the remaining suffix is searched
as a single window.

For medium-sized alternations with multiple compulsory pairs, a bounded
sample estimates which pair occurs less often. Acyclic graphs bound the
window by program size. For simple cycles a two-column recurrence bounds
the number of line feeds followed by a non-whitespace byte. It tracks
whether the previous byte was a line feed. A repeated class that can
consume both halves disables this bound.

### Counting matches

Static and dynamic patterns in both alphabets share one
[range and iterator](../include/rexc/detail/api/range.hh). Each iterator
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

### Extracting captures

Byte and Unicode matches share [capture storage](../include/rexc/detail/api/capture_slots.hh).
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
The [one-pass matcher](../include/rexc/detail/engine/one_pass.hh) can use this
interval or explicit whole-input anchors for up to 32 groups and 256
instructions. It tests the preferred branch first. A failed speculative
walk falls back once to the ordered matcher. Empty cycles use the general
engine. For a lazy delimiter followed by a negated class and a fixed tail,
the last excluded byte bounds the earliest legal delimiter. Anchored
chains with disjoint exits and mandatory tags can use the
[tagged JIT](../include/rexc/detail/jit/tagged.hh) with up to 32 groups.
Other programs retain ordered capture extraction. These passes preserve
the linear bound for an individual search with a fixed expression.

The [ordered scan](../include/rexc/detail/scan/ordered_scan.hh) handles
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
can build an [ASCII transition table](../include/rexc/detail/unicode/ascii_tags.hh)
on first use. A subject shorter than 255 bytes leaves one byte value free
to mark unset offsets. Each transition records the capture boundaries
crossed before consuming its byte. Ordered alternatives share a bounded
stack of 64 pending branches. After 128 steps plus 32 per input byte, the
ordinary matcher resumes at the first unreported search position. This
keeps the work bounded even for ambiguous repetitions. Unsupported
assertions and oversized tables use the ordinary matcher directly.

### Stress paths

A [fixed history plan](../include/rexc/detail/engine/history.hh) handles a greedy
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

For a Boolean full match, the [DFA runner](../include/rexc/detail/engine/run.hh)
can skip repeated bytes as soon as it verifies a uniform 16-byte prefix.
It still follows each transition until a byte returns the DFA to the
same state. If that happens inside the prefix, all remaining bytes in
the prefix leave the state unchanged. The runner uses byte 15 as the
reference for byte 16 (zero-based), compares subsequent bytes in 32-byte
blocks and checks the tail one byte at a time. Normal transitions resume
at the first difference. Later runs need their own verification.

For example, the [split_tags workload](https://gen740.github.io/rexc/benchmarks/?case=split_tags&outcome=hit&n=64&cpu=arm64#stress)
at *n* = 64 contains 65 copies of `a` and a final `b`. The old 96-byte
cutoff made this input take a transition per byte while *n* = 256
qualified for skipping. Both sizes now use the verified prefix. The
capture plan below allows this pattern to use the same Boolean check.

### Deriving captures from a full match

The [span analysis](../include/rexc/detail/engine/span.hh) runs at compile time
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

### Capture prechecks and runs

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

For full matches with captures and at least eight bytes, the ordered runner
can advance across identical bytes or a two-byte cycle. The pending instructions
must repeat in exactly the same order. Each new offset is either copied
from a fixed earlier slot or set to the current input position. If two
successive cycles increment exactly the same slots by the period and leave
all others unchanged, repeating the cycle preserves those increments.
For alternating input a snapshot keeps the previous pair's ordered threads
and offsets. Comparing overlapping 32-byte windows verifies the actual
input. A partial final pair goes through normal transitions.
The runner updates up to 64 live slots once for the rest of the run.
It still visits the boundary normally. Inputs without this regularity
keep per-byte execution. See the [stress protocol](../bench/pressure/README.md).

Static lazy searches reuse the same cycle and offset checks as the native
backend. For a proven cycle of one to four byte classes they can skip an
exact repetition of the corresponding bytes. Both engines retain the ordered
frontier when recycling a full transition cache.

### Native cycles

Dynamic searches can also share [native cycle verifiers](../include/rexc/detail/jit/hot.hh).
Every eighth visit to a state can trigger a check for a repeating cycle
of one to four byte classes, including multibyte UTF-8 paths. A cycle
must stay outside accepting paths and preserve inherited start offsets.
Fresh starts are reconstructed relative to the final complete cycle.
A partial cycle returns to ordinary transitions. The first publication
may allocate memory. A compiled expression caches up to 16 immutable
kernels across threads. Cache collisions and unavailable native slots
leave the ordinary lazy transitions in use. Bounded acyclic programs
skip the hot-state checks.

The [search driver](../bench/research/search.cc) measures warm calls with
one late match after a long repeating path. The UTF-8 case includes
validation. These [seven-batch medians](../bench/research/README.md)
measure cycle skipping on synthetic inputs near 128 KiB. They exclude
compilation and the first publication of each kernel.

| Input | M3 Max portable | M3 Max automatic | Core i9 portable | Core i9 automatic |
| --- | ---: | ---: | ---: | ---: |
| Repeated ASCII bytes | 441 µs | 36.8 µs | 773 µs | 88.1 µs |
| Repeated three-byte kana | 745 µs | 173 µs | 1,127 µs | 268 µs |

## Experiments

These warm medians use synthetic inputs on M3 Max and Core i9-9880H.
They are separate from the [byte-mode leaderboard](benchmarks/index.html).
The [drivers and raw results](../bench/research/README.md) include
short runs and dense inputs. These historical measurements predate automatic
tagged scanning and native search cycles.

| Operation | ARM64 | Intel | Reference on ARM64 / Intel |
|---|---:|---:|---|
| Static UTF-8 Kana spans, 136 KiB | 1.57 ms | 1.91 ms | Dynamic 1.66 / 2.09 ms |
| SIMD state loops, 128 KiB + 4 B | 6.49 µs | 8.22 µs | Default test 108 / 122 µs |
| Native hot loops, same input | 53.4 µs | 57.4 µs | SIMD 6.49 / 8.22 µs |
| Tagged JIT including groups, 69 B | 32.0 ns | 58.8 ns | Default match 71.2 / 113 ns |
| Four parallel chunks, 128 KiB | 24.7 µs | 39.3 µs | Default test 73.0 / 107 µs |
| 1,000 literals, sparse | 17.8 µs | 27.8 µs | Indexed 41.3 / 86.3 µs |
| 1,000 literals, dense | 10.2 ms | 21.7 ms | Indexed 10.6 / 21.9 ms |

[UTF-8 compilation](../include/rexc/detail/unicode/utf8_lower.hh) splits scalar ranges
at length changes and base-64 carries, producing byte alternatives that cannot begin on continuation
bytes. Validation excludes overlong encodings, surrogate values and
out-of-range scalars. This avoids a Unicode database. Scalar dot iteration
still costs 5.82 / 8.71 ms for 65,536 matches including validation.

The [static Unicode matcher](../include/rexc/detail/unicode/scalar_graph.hh) parses a
pattern during constant evaluation and stores its graph, capture names,
ASCII masks and flattened scalar intervals in fixed arrays. The static
and dynamic paths share the [ordered worklist](../include/rexc/detail/engine/threads.hh).
Two banks carry active captures across input positions. For pure scalar
patterns, distinct singleton ASCII predicates cannot enqueue together.
The bank capacity therefore includes the largest multiplicity of one
ASCII literal plus every other consuming instruction. Mixed byte and
scalar expressions keep a full bank because suspended threads can
originate at different byte offsets.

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

The [runtime Unicode matcher](../include/rexc/detail/unicode/scalar_plan.hh) reads interval
sets generated by [tools/unicode.cc](../tools/unicode.cc) from ICU 76.1.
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
continuation bytes. A [homogeneous repeat](../include/rexc/detail/unicode/scalar_run.hh) counts
scalars using ASCII masks and lazily initialized 256-codepoint bitmaps.
A rejected ASCII byte at the end of the minimum byte window excludes
every start in that window. Long bounded runs can also advance by
byte-identical copies of an already accepted scalar. Block comparisons
stop at the maximum count and never cross the input end.
A descending sequence of whole-run captures with the same predicate can
select the first fitting width from the count alone. Fixed
sequences can use a selective final byte and walk backwards by scalar.
When encoded widths and masked bytes are invariant, a SIMD filter tests
two offsets before checking each candidate against the original sets.

Fixed, capture-free sequences up to 64 scalars can instead use
[Shift-And](../include/rexc/detail/unicode/scalar_mask.hh). A 32-byte ASCII test
allows direct lookup of the position mask for each byte in the block.
The same active bits survive a switch to scalar decoding. For alternatives
with a shared distance between UTF-8 continuation bytes, a
[scalar filter](../include/rexc/detail/unicode/scalar_choices.hh) checks those
bytes together, then verifies the full sequence in branch order.
For a repeated class on both sides of a literal drawn from that class,
[interior search](../include/rexc/detail/unicode/scalar_interior.hh) chooses a
rare pair inside the literal and expands the hit to its containing run.

A [scalar prefix](../include/rexc/detail/unicode/scalar_prefix.hh) can use two
UTF-8 bytes from an internal literal after disjoint greedy runs. The
matcher verifies the literal and walks both runs backwards before
resuming ordered matching. The original input supplies word context.

For alternatives ending in a universal scalar, the
[single-scalar plan](../include/rexc/detail/unicode/scalar_single.hh) records
which second characters could extend a higher-priority match. It checks
32 ASCII bytes at a time and leaves the last for lookahead. When all
31 matches are certain, the iterator returns the first and advances
through the next 30 inline. Uncertain positions go through the regular
matcher. The iterator resolves captures on demand. A fixed or bounded positive repeat of a single scalar
predicate can also retain just its bounds without expanding every copy.

Start-anchored [capture chains](../include/rexc/detail/unicode/scalar_chain.hh)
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

For [padded keywords](../include/rexc/detail/unicode/scalar_keywords.hh), the
dictionary finds a whole ASCII token with Unicode word boundaries.
If both captured padding classes exclude word characters, the matcher
can extend the token greedily in both directions without crossing the
search start or consuming another word.

For [whole Unicode words](../include/rexc/detail/unicode/scalar_words.hh) bounded
by two word boundaries, a maximal run supplies both endpoints. The
minimum length counts scalars. The returned view retains byte offsets.
If each alternative captures a fixed number of scalars from the same
subset of the word class, the first branch of each width wins. A scalar
outside that subset but inside the word class invalidates the whole word.
For example, a leading digit prevents a Cyrillic-only branch from matching
the remainder of the same word.
ASCII-only inputs can use [word bit masks](../include/rexc/detail/scan/word_runs.hh).
For a minimum of at least 16 scalars, the matcher can also process ASCII
blocks inside mixed input. Only the leading and trailing runs in a 16-byte
block containing a separator can extend into another block.

The Rebar adapters split lines identically for every engine. Each line
excludes its LF or CRLF terminator. A final bare CR remains part of the input.

Large scalar graphs with at most seven distinct non-ASCII predicates can
use [projected columns](../include/rexc/detail/unicode/scalar_columns.hh). An ASCII
byte maps to itself. Each non-ASCII scalar maps to its exact predicate
membership mask. An offset map recovers the original byte spans. Unsupported
graphs and ill-formed input use the ordinary scalar matcher.

Large literal dictionaries use an [ordered trie](../include/rexc/detail/scan/dictionary.hh).
For tries with at least 1,024 nodes and maximum depth 32, dense transitions
near the root replace failure links. A byte absent from the entire dictionary
rules out every candidate whose minimum-width window includes that byte.
The depth cap bounds the verification work per position. Deeper tries use
Aho-Corasick failure links. For matches ending at one position the longest
terminal suffix starts first.
Across positions the earliest start wins, with ties resolved by source order.
A [two-byte prefilter](../include/rexc/detail/scan/scan_keys.hh) can group up to
64 distinct keys into eight SIMD buckets. If all entries share a prefix
of at least four bytes after masking ASCII case, the filter can pair the
first byte with a later byte of that prefix. The trie verifies all candidates
against the original bytes. Dense streams of three or more distinct keys
can disable the filter for the remainder of the search.
[Whole-word dictionaries](../include/rexc/detail/scan/keywords.hh) check both
boundaries and record the winning group when a capture covers the token.

For alternatives with one whole-token capture per branch, the
[token DFA](../include/rexc/detail/engine/token_dfa.hh) uses disjoint byte ranges
in the same column whenever every predicate and word classification
agrees. The table is limited to 512 states and 128 byte classes plus EOF.
Transitions store the destination row offset alongside the state ID.
A transition can record a winning group and keep higher-priority paths
alive. Long unresolved partial matches and non-ASCII input in a projected
Unicode table return to ordinary search. States are built on demand under
a lock and published as immutable rows. The first search may build rows
that subsequent searches reuse. The reverse index of a bidirectional search
is also deferred until a forward hit needs start recovery.

Large byte programs can cache [entry closures](../include/rexc/detail/scan/entry.hh)
for both word-boundary contexts. With at most 256 bytes left, a short
search tries those entries in priority order before allocating the full
thread banks. The probe records up to 64 deferred alternatives and 64
capture writes. It restores the write position when trying the next
alternative. Span-only iteration can skip tag writes. If either stack
fills or the probe reaches 2,048 instruction steps, the ordered matcher
restarts at the same search offset. The probe publishes no partial match.

For capture-free alternatives with fixed keys, a bounded gap and a fixed
suffix, the [key verifier](../include/rexc/detail/scan/key_choices.hh) can
handle every operation without building a DFA. Chained optional splits
and a shared exit normalize to the same greedy run. Each skip in a
shared run must lead to the same exit. The planner admits up to eight
branches with a combined work estimate of at most 2,048 byte checks
per candidate. For each bounded branch it charges the prefix length,
the optional run length and one suffix comparison for every possible
exit. Terminal class loops have no suffix to retry. Full matching tries
later alternatives when a preferred branch only matches a prefix.

[Branch filters](../include/rexc/detail/scan/branch_filter.hh)
derive necessary byte pairs independently for up to four alternatives.
Search limits lookahead to 2 KiB per block and verifies ties in expression
order. Only a terminal class loop with no remaining checks can be consumed
greedily in this path.

For greedy finite bounds with more than 32 optional copies of a
non-nullable subexpression, all optional splits share a single exit.
Trying fewer identical copies after a skip would revisit the same paths.
The dynamic range retains the large program's thread banks between
increments. Match copies own their capture arrays independently.

If a fully anchored sequence consumes arbitrary bytes with one unbounded
class loop, the input length determines the loop length. Capture offsets
before and after it can be computed from either edge of the match.
This also handles empty groups at the end of the input.

The [lazy DFA](../include/rexc/detail/experimental/loop.hh) builds a 256-bit
self-loop set for each visited state.
Two nibble lookups test 16 bytes at once. This is safe for boolean
acceptance because skipping a loop preserves the state including any word
boundary context. The original hot-state experiment emitted scalar machine code on
the eighth loop visit. SIMD won on long runs and the default engine won
on the 11-byte input, so the experimental full-match loop cache uses SIMD.
The dynamic search cycle verifier above tracks start offsets separately.

The [tagged compiler](../include/rexc/detail/jit/tagged.hh) writes
capture positions at deterministic transition boundaries. Its
[kernels](../include/rexc/detail/jit/jit_kernel.hh) share page
protection and cache flushing with the main JIT. A disjoint delimiter
proves when to leave a greedy or lazy byte loop. For a lazy loop the
exit must require a byte outside the loop class. An earlier exit would
fail at that byte, so consuming the entire run preserves priority. A
trailing lazy loop can consume the entire run when an explicit end
anchor requires it. Prefix matching keeps the original lazy behavior.
Ambiguous tag histories and arbitrary alternatives are outside this subset.

The [chunk engine](../include/rexc/detail/experimental/parallel.hh) computes
all incoming states for each of four 32-byte chunks with TBL or PSHUFB, then composes their maps in order. It never
needs to replay a failed guess. These measurements use elapsed time.
They do not establish cycles per byte.

The dictionary filter intersects three byte positions in two banks of
eight buckets. Exact checks remove false positives. Repeated candidate
blocks or overlapping banks in large dictionaries switch the remaining
suffix to a first-byte index. Without that switch the dense 1,000-word
input took 242 / 333 ms. All these scans are linear in subject length
for a fixed compiled pattern or fixed dictionary. Dense dictionary checks
can still scale with the number and length of the words.

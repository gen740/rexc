# Engine and memory use

Static and dynamic patterns share [syntax handling](../include/rexc/detail/compiler.hh).
Both use the same [program representation](../include/rexc/detail/program.hh).
The [static plan](../include/rexc/detail/static_plan.hh) uses C++20 constant
evaluation to build the program once per pattern in a translation unit.
A bounded intermediate holds the result after the compiler's temporary vectors
are destroyed. The compiler writes DFA transitions directly into that storage.
For patterns without word boundaries, each active byte instruction adds its
destination only to the classes it accepts. Patterns with word boundaries
use the runtime compiler's per-class traversal to account for left and right
context. Only the used entries go into the final arrays. The
[runtime plan](../include/rexc/detail/compiled.hh) owns the compiled program, search filters and native code.

- **Full-match tests.** `test` uses a DFA with a transition table compressed
  by character class. For word boundaries the DFA remembers whether the
  previous byte was a word character. It resolves assertions using that bit
  and the next byte, treating both input edges as non-word context. For short, fixed-width static patterns, the compiler
  precomputes byte tests and capture positions. For a leading byte class
  followed by a repeated ASCII class, NEON, SSSE3 and Wasm SIMD128 paths validate 16
  bytes at a time with two nibble lookups. Define `REXC_DISABLE_SIMD` to
  disable this specialization.
- **Direct compilation.** For simple dynamic patterns, a bounded
  [parser](../include/rexc/detail/direct.hh) tracks open groups on the stack
  and skips the syntax tree, NFA and DFA. It accepts fixed sequences of up
  to 64 bytes made of literals, contiguous byte ranges, exact byte repeats,
  optional outer anchors and up to eight captures. It also handles a single
  contiguous class with `+` or `*`. The source limit for this optimization
  is 120 bytes. Other patterns use the general compiler.
- **Large programs.** The parser groups long runs of literal bytes and
  balances long dynamic concatenations and alternatives. Raw literals of
  256 bytes or more use a Knuth–Morris–Pratt prefix table. Other dynamic
  patterns above 256 instructions or 2,048 DFA states use the
  [large-program matcher](../include/rexc/detail/large.hh). It checks
  straight paths directly and runs branching paths with an explicit
  worklist. Each instruction enters the closure at most once per position.
- **JIT.** On macOS and Linux with little-endian
  [AArch64](../include/rexc/detail/jit_arm64.hh) or
  [x86-64](../include/rexc/detail/jit_x86.hh), emitters patch local branches
  before publishing an image. Direct plans use stack storage. General DFA
  compilation uses a temporary heap buffer. The
  [shared code slab](../include/rexc/detail/jit.hh) reserves 16 MiB of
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
- **Dispatch.** `re->jit_enabled()` reports whether native code is available.
  `re->code_size()` reports emitted bytes, or zero without a JIT image.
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
  `rexc::compile(pattern, rexc::Backend::portable)` per pattern or
  `-DREXC_ENABLE_JIT=OFF` in CMake or the `REXC_DISABLE_JIT` macro.
- **Search and captures.** The [matching engine](../include/rexc/detail/run.hh)
  uses an ordered Thompson NFA for general patterns. A
  [sequence scanner](../include/rexc/detail/sequence.hh) recognizes unambiguous
  byte loops and optional bytes. It records capture offsets directly and can
  search for a mandatory delimiter after disjoint runs. If verification exceeds
  its work budget, it retries with the general matcher.
  At each input position, the general matcher keeps the
  highest-priority path reaching each instruction. Lazy quantifiers try the
  exit before the consuming branch. Greedy quantifiers do the reverse. For a fixed pattern, a
  single match or search takes linear time in the input length. Specialized
  [byte scans](../include/rexc/detail/scan.hh) support fixed-width sequences
  and [character class runs](../include/rexc/detail/scan_class.hh). Fixed paths can
  skip to a required literal byte. Literal alternatives with a shared final byte search for
  that byte first, then resolve matches by start position and source order.
  Otherwise a shared initial uses a single-byte search. Two branches with
  distinct initials use a vector scan for either byte.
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
The [SIMD configuration](../include/rexc/detail/simd.hh) selects the
available intrinsics for all scanners.

- [Fixed-width filters](../include/rexc/detail/scan_literal.hh) can compare two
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
- [Capture-free iteration](../include/rexc/detail/compiled.hh) stores up to
  64 literal bytes for unanchored direct plans. These literals and standalone
  byte classes from the general compiler can update just the whole-match
  span during iteration. This also works for non-empty runs of a single
  class. The static run matcher uses a 256-entry membership table.
  AVX2 can retain lane membership across successive nonempty ASCII runs.
  No named group lookup needs the compiled pattern
  in these results. A proven anchored miss skips the expression copy.
  The [literal cursor](../include/rexc/detail/scan_cursor.hh) retains
  exact three-byte match masks across iterator increments.
  AVX2 can also keep a 64-bit mask of candidate starts for capitalized
  literals. Each candidate still needs verification of the remaining bytes.
  For two disjoint runs before a literal and an optional mirror pair of runs
  after it, a 256-byte table distinguishes the classes during verification.
  The table shares storage with the dynamic suffix plan.
- [Fixed windows](../include/rexc/detail/window.hh) can also handle
  alternatives with identical widths and capture locations. A shared
  literal filter skips candidates and the DFA verifies the complete window.
  A leading start anchor restricts the check to offset zero.
- [Delimited runs](../include/rexc/detail/delimited.hh) recognize repeated
  classes around one required byte and a separate shape with a literal
  delimiter, overlapping body classes and optional fields. They require
  unambiguous boundaries and do not handle captures. For `A+ x B+ y B+`,
  a literal `x` outside both classes fixes the split. When `y` belongs to
  `B`, the scanner checks for it in the interior of the maximal body run.
- [Prefix scanning](../include/rexc/detail/scan_alternatives.hh) handles literal
  alternatives with or without a shared greedy, non-empty class run. AVX2 compares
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
- [Suffix scanning](../include/rexc/detail/suffix.hh) handles a class repeated
  one or more times followed by a literal from that class. It finds the
  earliest eligible run and uses its last matching suffix. For eligible
  three-byte suffixes, SIMD checks three streams and the iterator reuses
  the remaining positions. A forward pass inside that run resolves
  overlapping suffixes in greedy order. For a bounded
  optional run between disjoint delimiters, it checks the right delimiter
  and walks left no farther than the repeat limit. A single required class
  before the closing delimiter can also use this check when it is a subset
  of the repeated class.
- [End-anchored runs](../include/rexc/detail/sequence.hh) recognize a fixed
  prefix followed by a captured, repeated choice of two single-byte classes
  and the end anchor. The last prefix byte must be disjoint from the loop.
  This lets the matcher walk backward once to align the prefix. The capture
  holds the last iteration and remains unmatched after zero iterations.
- [Lazy DFA search](../include/rexc/detail/lazy.hh) builds transitions for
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

The transition cache is local to a single runtime search.
It holds up to 48 states, 32 instructions per state,
64 byte classes and 256 transitions. The cache and offset banks occupy
about 16.5 KiB of stack on a 64-bit build. Each search in `find_all` starts
with a fresh cache. Its setup cost can outweigh reuse on dense matches.

Eligible capture-free searches with at least 512 bytes remaining can use
this cache when other scanners do not apply. Constant evaluation, captures
and short inputs keep their existing paths. On an unsupported instruction
or cache overflow, the lazy matcher transfers its ordered byte instructions,
start offsets and any tentative match into the Thompson runner. Both backends
resume at the byte whose transition failed. When even the initial closure
cannot fit, the ordinary runner starts at the requested offset.

### Stress paths

A [fixed history plan](../include/rexc/detail/history.hh) handles a greedy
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

For a Boolean full match, the [DFA runner](../include/rexc/detail/run.hh)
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

The [span analysis](../include/rexc/detail/span.hh) runs at compile time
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
exact repetition of the corresponding bytes. On cache exhaustion both
engines still transfer the ordered frontier at the failing byte.

### Native cycles

Dynamic searches can also share [native cycle verifiers](../include/rexc/detail/hot.hh).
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

[UTF-8 compilation](../include/rexc/detail/utf8_lower.hh) splits scalar ranges
at length changes and base-64 carries, producing byte alternatives that cannot begin on continuation
bytes. Validation excludes overlong encodings, surrogate values and
out-of-range scalars. This avoids a Unicode database. Scalar dot iteration
still costs 5.82 / 8.71 ms for 65,536 matches including validation.

The [lazy DFA](../include/rexc/detail/experimental/loop.hh) builds a 256-bit
self-loop set for each visited state.
Two nibble lookups test 16 bytes at once. This is safe for boolean
acceptance because skipping a loop preserves the state including any word
boundary context. The hot-state experiment emits scalar machine code on
the eighth loop visit. SIMD won on long runs and the default engine won
on the 11-byte input, so the experimental full-match loop cache uses SIMD.
The dynamic search cycle verifier above tracks start offsets separately.

The [tagged compiler](../include/rexc/detail/tagged.hh) writes
capture positions at deterministic transition boundaries. Its
[kernels](../include/rexc/detail/jit_kernel.hh) share page
protection and cache flushing with the main JIT. A disjoint delimiter
proves when to leave a greedy or lazy byte loop. For a lazy loop the
exit must require a byte outside the loop class. An earlier exit would
fail at that byte, so consuming the entire run preserves priority. A
trailing lazy loop has no such proof and keeps its ordinary semantics.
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

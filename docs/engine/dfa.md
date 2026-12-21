# Lazy DFA search

A lazy DFA computes transitions as the input visits them. The compact cache lives for one search. Larger plans can share transitions across searches.

The compiler [splits the byte alphabet](../../include/rexc/detail/compiler/program.hh)
where a predicate changes. Word boundaries add cuts between word and non-word
bytes. Token and bidirectional DFAs can compare one byte per interval to merge
equivalent columns. Small lazy tables can keep the intervals as they are.

## Counting byte matches

The [counting DFA](../../include/rexc/detail/engine/count_dfa.hh) can
combine two to four byte transitions in one table lookup when there
are few distinct byte classes. Each entry preserves the next row and
the number of matches. A missing entry returns control to the ordinary
walk. The optional table is capped at 524,288 entries (2 MiB).

The first candidate also helps estimate the cost of counting. For a run
followed by a mandatory separator, a large initial gap favors scanning
for the separator and recovering the run backwards. Dense separators
favor the shared rows. Both paths verify the same match boundaries.

For short literals, a repeated title can make a whole book look dense.
The matcher samples three interior windows on long inputs before using
the exact SIMD counter. Sampling only chooses the algorithm.

## Captures in dynamic expressions

When alternatives have a branch filter or a shared prefix, the search
uses it before extracting captures. This lets the range iterator skip
long gaps between matches.

The [tagged cache](../../include/rexc/detail/engine/tagged_rows.hh) shares
transitions across calls. A state records ordered instructions and the
registers that hold capture boundaries. All saves on one transition share
one input offset. Earlier alternatives keep priority, even when a shorter
match is already available.

Eligible nonempty programs fit in 64 instructions and have up to three
captures. The cache reserves 256 state slots and limits each row to 65
columns including EOF. A busy or exhausted cache returns control to the
ordinary matcher. A single short call skips construction.

If the leading thread is a greedy loop that accepts every ASCII byte
except possibly LF, it can advance over verified ASCII blocks before
the next newline. If the suffix fails, one ordinary walk from the
original offset recovers any earlier exit. The retry disables speculation.

## Compact cache

- [Lazy DFA search](../../include/rexc/detail/engine/lazy.hh) builds transitions for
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

## Skipping candidates

Eligible capture-free searches with at least 512 bytes remaining can use
this cache when other scanners do not apply. A separate dynamic plan can handle captures and short inputs. Rows use the actual alphabet
width. On a cache miss with no free states or transitions, the matcher
rebuilds just the initial state and the current ordered frontier. It keeps
the start offsets and any pending acceptance, then consumes the same byte.
An unsupported instruction or a frontier wider than 32 instructions
transfers control to the Thompson runner at that position. If even the
initial closure cannot fit, search starts at the requested offset.

The [edge scanner](../../include/rexc/detail/scan/edge_scan.hh) can avoid repeated
work across iterator increments for an ordered choice of the form
`C*D|E`, where each letter stands for a byte class. It records the last
eligible exit through `D` and the first position beyond the run it inspected.
Until that position, later starts after the last exit can only match `E`.
The cursor belongs to the iterator, so concurrent searches stay independent.

## Bidirectional span search

The dynamic byte engine can use [two lazy DFAs](../../include/rexc/detail/engine/bidirectional.hh)
on non-empty programs outside the compact graph budget. Compact captured
programs also qualify when the eager table is absent, a lazy loop is
present, or the estimated branching cost is high. Two alternatives with
fixed three-byte prefixes can qualify without captures. A proven prefix
or a complete direct verifier takes precedence. There is no minimum subject length beyond the pattern's
minimum width. Context-dependent assertions keep the original input and
matcher. A plain start assertion reachable only after consuming a byte is
a dead path.

For eligible assertion-free programs, the first span search initializes
the forward DFA. A once flag publishes it to all readers. Reverse traversal
is initialized only when needed. Captures can use a separate one-pass
extractor prepared at compile time, so a full match can skip the search
tables entirely. The first search pays for setup and new transitions.

For large graphs with boundary assertions and a reusable entry closure,
[frontier filtering](../../include/rexc/detail/engine/frontier.hh) can accelerate
iteration. Each iterator owns its transition cache. A state records
the active program counters and the preceding word or newline context.
The hot loop reads a 512-byte row of 256 transitions. Active instruction
lists live separately. Row zero always leads to a cache miss, so an
uncached state can use the same lookup without losing its active list.
A transition that kills every older path advances the earliest possible
start. On possible acceptance, the ordered verifier resumes at that start
on the original input. At most 32,766 states and 1,048,576 frontier entries
are cached. Excess states are stepped directly and can rejoin a cached
state. The filter never decides capture priority.

## Recovering the start offset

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

### Skipping runs in either direction

With two fixed prefixes, AVX2 and NEON can also skip mixed input inside a
loop. A byte that takes a nonaccepting state back to itself proves the same
transition for every byte that agrees on all active predicates. The row
combines up to two such sets. If at most three bytes remain outside them,
the scanner jumps to the next possible exit and resumes the DFA there.
The proof occupies one extra 32-bit slot per row, separate from the byte
columns. Accepting states still record each possible endpoint.

## Required inner literals

An [internal literal filter](../../include/rexc/detail/scan/inner_literal.hh) samples
up to 64 single bytes or fixed-distance pairs on one path. It intersects
constraints at every choice, ignoring optional loop bodies. Only a proof
across all paths permits a skip. For example, a scheme may be optional in
a URL expression even when a dot is mandatory. After a SIMD scan, the
filter backs up over a conservative alphabet of possible prefixes. One
forward search covers all remaining candidates. This avoids restarting a
long verification at each false hit.

When every cycle consumes one byte from a known class, the number of
bytes outside the union of those classes is bounded by the number of byte
instructions. The [inner literal filter](../../include/rexc/detail/scan/inner_literal.hh)
uses that bound on either side of a mandatory pair to find candidate windows.
It merges overlaps before searching so greedy matches and branch priority
survive. Unbounded runs inside a window can include arbitrary amounts of
whitespace. Position assertions disable this partition. If computing the
bounds costs more than one input pass, the remaining suffix is searched
as a single window.

For alternations with two compulsory pairs, each iterator samples up to
32 KiB once and keeps the rarer pair for later windows. Acyclic graphs bound the
window by program size. For simple cycles a two-column recurrence bounds
the number of line feeds followed by a non-whitespace byte. SIMD finds
line feeds in both directions, then the scanner checks each following
byte. A pattern such as `\s*.+\s*` can still cross physical lines.
A repeated class that can consume both halves disables this bound.

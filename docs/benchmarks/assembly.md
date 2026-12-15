# Search bottlenecks on ARM64 and x86-64

The [report](index.html#external) shows current timings. See
[search changes](#assembly) and [historical baselines](#history) for
before-and-after measurements. The snippets below are
selected instructions from the [compiler probes](../../bench/rebar/probes.cc).
The probes use the public APIs and the same patterns as the extraction tests.
The comparison uses Apple Clang 21 on M3 Max and GCC 15.2 on i9-9880H.
These are compiler-generated search paths. The native DFA emitter specializes
full-match tests and some fixed-width candidates. Its presence alone does
not explain a search result.

## Results since 41a4425

On both hosts, revision `2987a6c` led 50 of 50 dynamic comparisons
and 17 of 17 static comparisons. The relative geometric mean was 1.000×
for each suite. The smallest dynamic leads were 5.3% on ARM64 (`quick`)
and 3.3% on Intel (`easy0-1mb`). These rankings describe the measured
inputs and machines. They do not imply a lead on arbitrary patterns.

On ARM64, `ing` fell from 6.03 to 3.05 ms and `ip` from 1.84 to
1.09 ms. On Intel, `before-after-holmes` fell from 65.3 to 28.1 µs
and `easy0-32` from 38.9 to 23.8 ns.

The [before and after tables](#assembly) include regressions.
Across 67 alternating comparisons, the geometric mean of median
time ratios was 0.891 on ARM64 and 0.889 on Intel. Four ARM64 cases
slowed by over 5% in paired runs (`name-alt4`, `the-lower`, `name-holmes`
and `simplified-short`), as did Intel `long-needle2`. Separate Micro
runs also showed slowdowns above 5% for five ARM64 and three Intel
measurements. Micro was not paired.

## What the original path paid per transition

[Runner::visit](../../include/rexc/detail/engine/run.hh) checks a per-position
visited stamp, fetches an instruction and follows priority branches. When
a byte matches, it computes the address of the next thread's register bank
and copies offsets. Apple Clang generated the following instructions in the
original email probe.

```asm
mul     x10, x10, x8
add     x0, x9, x10, lsl #3
lsl     x2, x8, #3
mov     x1, x20
bl      _memmove
```

The stride includes two slots for the complete match even when no groups
are requested. GCC's dynamic fallback also contains address arithmetic
and an out-of-line copy.

```asm
imulq   %rsi, %rdi
addq    32(%r8), %rdi
cmpq    $1, %rdx
je      .L197
movq    %rsi, %rdx
movq    %r9, %rsi
movq    %r8, -32(%rbp)
movl    %r10d, -24(%rbp)
call    memmove@PLT
```

The slow path remains necessary for ambiguous patterns. Moving it behind
a separate function lets successful scans avoid reserving its large stack
frame. An intermediate ARM build also emitted nine 16-byte zero stores per
candidate for capture tags. The final sequence builder verifies unconditional
writes to all tags before enabling the scanner, so these stores disappear.

## Why the three extraction cases improved

- **Email.** A disjoint class run before a mandatory delimiter lets the
  scanner locate `@` and rewind over the local part. In the ARM probe,
  `mov w1, #64` precedes `bl _memchr`. An indexed load, variable shift and
  `tbz` test membership while walking backwards. The benchmark has many
  incomplete addresses. Direct validation of the rest of each candidate
  is also important.
- **URL.** A fixed prefix and one optional byte leave two possible offsets
  for the next literal. The scanner searches for a colon, checks for two
  slashes, then tests the earlier possible start first. GCC emits
  `movl $58, %esi` and `call memchr@PLT`, followed by bounds checks and
  `cmpb $47, 1(%rdx)` and `cmpb $47, 2(%rdx)`. This rejects the frequent
  malformed single-slash candidates before running the rest of the pattern.
- **Access logs.** The next field delimiter cannot belong to the preceding
  repeated class. A single cursor can write the three pairs of offsets at
  their boundaries. For the timestamp close and following space, GCC emits
  `cmpb $93, (%rdi,%rdx)` and `cmpb $32, 1(%rdx,%rdi)`. Apple Clang emits
  immediate comparisons with 93 and 32. Dynamic sequences still decode
  instructions. Static sequences specialize class tests at compile time.
- **Long needles.** A uniform leading pair and a distinct final literal
  allow the dynamic direct compiler to select the last byte as the filter.
  This works particularly well on RSC's long near-matching prefixes. A
  corpus with frequent final bytes can reverse this advantage.

## Search plans and remaining costs

The [previous trace](pre-lazy-trace.csv) and [current trace](trace.csv)
count visits to the Thompson runner in a separate dynamic build. They include
visits that stop immediately at a duplicate-state check. A zero indicates that
the runner was bypassed. The lazy DFA still examines instructions when it
builds a transition. Those operations are outside the Thompson visit count.

| External case | Previous visits | Current visits | Current search path |
|---|---:|---:|---|
| name-alt4 | 1,790,241 | 0 | Multiple prefixes and a greedy class |
| ing-suffix | 2,302,556 | 0 | Last suffix in the earliest eligible run |
| ing-suffix-limited-space | 15,368,169 | 0 | Bounded reverse check |
| match-class | 0 | 0 | SIMD class rejection |
| quotes | 6,677,976 | 0 | Closing delimiter and bounded reverse check |
| one-pass-short | 125 | 0 | Anchored trailing run |
| one-pass-short-not | 140 | 0 | Trailing run with an unanchored prefix |
| ip | 48,107,780 | 0 | Lazy DFA |

**Two-byte filters.** A pair of required bytes can screen candidate
windows before full verification. The dynamic plan can select the rarer
`q` and `j` in `aqj` and adjust the candidate start back by one. For
capitalized literals such as `Twain`, it keeps the capital and selects
a less frequent lowercase letter, here `w`. The ordering approximates
English letter frequencies and only affects filtering.

ARM64 checks four 16-byte blocks together. Clang combines `cmeq.16b`
masks with `and.16b` and `orr.16b`, then tests all 64 starts with
`umaxv.16b`. On a hit, `shrn.8b` packs the retained masks in position
order. Keeping the masks avoids rescanning a positive block. The static
`shing` probe also bypasses the general filter dispatch. On AVX2, two
32-byte comparisons feed a single combined zero test with `vpor` and
`vpmovmskb`. Only a positive block needs the individual lane positions.

**Frequent three-byte words.** On ARM64, testing the outer two
letters of `aei` admits many false hits. A pilot that read all three
streams unconditionally did more work on this text. Instead the compiler
identifies three-letter literals whose bytes are all high-frequency
letters. NEON tests the first two bytes as a halfword at both alignments.
Four pairs of loads cover 64 starts. `cmeq.8h` and a combined zero check
let the scanner skip an entire block. A positive block still requires
all three bytes to match. During iteration the scanner can retain
multiple exact hits in one mask, dropping starts that overlap a match.

**Capitalized words and nearby runs.** On AVX2, `The` and `Holmes`
use two byte positions to screen 64 starts. The first mask reduction
only answers whether the block is empty. On a positive block the scanner
combines two `vpmovmskb` results into a 64-bit mask. The iterator consumes
the lowest candidate before looking at later ones. For a three-byte word
the verifier only needs to read the remaining byte.

For `\w+\s+Holmes` and `\w+\s+Holmes\s+\w+` the old scanner rewound
from each `H` and then decoded the sequence. The new scanner checks
the literal before walking either side. A 256-byte table distinguishes
the two disjoint classes. The plan requires a literal of at least two
bytes, a proven boundary between the second run and the literal, and
no captures. After a failed check the next possible literal starts
one byte later, preserving overlapping candidates.

**Sparse literals.** For long dynamic literals NEON first probes the
last byte over 128-byte blocks. A false hit switches to the usual paired
filter. On Intel, `zqj` was within 0.4% of RE2 in the first full run.
After a sparse first hit fails its two-byte-distance check, AVX2 can
search eight aligned vectors together. GCC emits eight
`vpcmpeqb` instructions, seven `vpor` operations and one `vpmovmskb`
for the empty-block check. It switches to paired comparisons
if more than four initials occur in one vector. Switching after just
two hits slowed the English prose pilot because of doubled letters.

**Folded pairs.** For `(?i)Sherlock` and `(?i)Twain`, the scanner folds
the selected pairs (`S/k` and `T/w`) with `0x20` and checks both positions together. This transformation
only applies to exact ASCII upper/lower pairs. The normal verifier checks
the complete window, including punctuation and non-ASCII bytes. In the
`folded` probe, Apple Clang emits `movi.16b` with 32 once, then `orr.16b`
before each `cmeq.16b`. GCC uses `vpor` on the two input streams, combines
the `vpcmpeqb` results with `vpand` and reads the lane mask with
`vpmovmskb`.

**Fixed windows with captures.** The [release trace](v0.1.0-trace.csv)
recorded two Thompson visits for an anchored miss and thirteen for a hit.
The earlier matcher already checked only position zero. The remaining
cost included range ownership and building an empty match. For anchored
fixed windows, dynamic `search` and `find_all` now reject a short input
or an impossible initial before that work. A rejected range has no
compiled expression and its iterator has no match. These are two logical
checks. The generated code also loads metadata and branches.

The same analysis looks through capture tags in `quick`. All four branches
have an `A` at positions zero and three. These two required bytes form a
safe filter. A candidate still has to pass the full DFA, which distinguishes
the four legal prefixes and verifies the 16-byte tail. Fixed tag locations
recover both captures. The benchmark still scans each line separately.
The untimed trace went from 260,548,077 Thompson visits to zero.

**Delimiter checks.** In the URI workload, the scanner checks `://` and
walks back across the scheme. The first body class is contained in the
second. Once the first two bytes satisfy the respective classes, consuming
the maximal run of the broader class gives the same end as a greedy split.
Both remaining fields are optional. For `.*.*=.*`, a required equals sign
identifies a matching line. The scanner finds its boundaries without
enumerating ways to divide the two leading repetitions.

**Bounded quotes.** The closing quote must follow a punctuation mark.
The scanner tests both quote bytes in parallel, checks the preceding
punctuation, then walks back at most 30 non-quote bytes to find the opener.
Neither quote belongs to the body class, so a failed opener cannot hide an
earlier valid start for that closing delimiter.

**Repeated capture before the end anchor.** In `.bc(d|e)*$`, the prefix
ends with `c`, which cannot belong to the trailing run. Scanning backward
over `d` and `e` gives a unique boundary. The matcher checks the prefix
there and requires offset zero for the variant with `^`. Only the last
iteration supplies the capture. If the classes overlap, this shortcut
cannot establish a unique boundary and the general matcher remains available.

**Rebar email.** The pattern `[\w\.+-]+@[\w\.-]+\.[\w\.-]+`
allows dots inside both domain runs. The scanner finds an `@`, requires
a local byte on the left and reads the entire domain run on the right.
A dot must occur strictly inside the run. Every legal split produces
the same final span. Only a successful candidate needs a backward scan,
which stops at the caller's start offset. Since `@` belongs to neither
class, consecutive domain scans cannot overlap. This preserves linear
search even with a long series of malformed addresses.

The [e1bfe14 trace](e1bfe14-trace.csv) counted 20,539 NFA visits and
7,755 register copies. The [new trace](trace.csv) records zero for both
and retains the expected count of 92 matches. The ARM64 sparse scan
combines eight independent equality masks before reducing to a scalar.
The synthetic email benchmark uses a different pattern and input.

**Literal alternatives.** A block containing one possible initial used
to trigger a scalar scan over up to 32 positions. On prose, a longer list of
initials made those blocks common. For `name-alt3` the new filter assigns
one bit to each of seven branches. It loads the same vector width twice,
one byte apart. Four table lookups intersect the low and high nibbles
of both bytes. For example, `Sh` keeps only the bit for `Sherlock`.
A nonzero lane still needs full verification. The first matching lane
wins, with the lowest matching bit taking priority for ties.

Apple Clang emits four `tbl.16b` lookups for 16 starting positions,
then `cmeq.16b` and `shrn.8b` to identify nonempty lanes. GCC emits
four `vpshufb` instructions for 32 starts on AVX2. Both implementations
skip the store of branch masks when there are no hits. The earlier AVX2 probe
ended its candidate check with these instructions.

```asm
vpand      %ymm1, %ymm0, %ymm0
vpcmpeqb   %ymm3, %ymm0, %ymm1
vpmovmskb  %ymm1, %eax
xorl       $-1, %eax
movl       %eax, 88(%rsp)
je         .L221
vmovdqa    %ymm0, 128(%rsp)
```

`Sherlock|Street` has only one initial, so the engine searches for `S`
directly, using the same sparse ARM64 scan as the email delimiter.
With two distinct initials and at least two bytes in each prefix,
AVX2 compares 16-bit words at even and odd starts (`vpcmpeqw`). Four
vectors cover 64 starts. Their OR rejects empty blocks, and a blend
restores lane order for candidates. The initial identifies the only
possible branch in both `Sherlock|Holmes` and `Sher[a-z]+|Hol[a-z]+`.

**Separated literals.** The old `Sherlock\s+Holmes` path found an `S`
and interpreted the sequence byte by byte. It now uses the same paired
prefix filter as `Sherlock`, verifies the prefix, consumes the whitespace
run and checks the suffix directly. This plan accepts capture-free
expressions with up to 48 literal bytes, a prefix of at least two bytes
and a nonempty suffix. Both bytes bordering the run must lie outside
its class. This prevents a failed suffix from causing repeated scans
of a long run.

**Near misses.** Both older Intel probes called the general filter and
byte search. Timings alone cannot attribute the earlier regression to a
particular instruction. The new AVX2 path screens repeated byte ranges.
Checking every vector also slowed sparse logs. A library byte search
now locates the first possible window before the range check begins.
For `ERROR-[0-9]{4}`, it subtracts the lower bound and uses saturating
subtraction to test the range. Four shifted copies of the resulting
digit mask intersect the initial mask. A step of 29 preserves windows
crossing the vector boundary. False candidates such as `ERROR-12x4`
drop out before full verification.

**Uppercase alternatives.** In the Bare tags workload the filler contains
only lowercase ASCII. Every uppercase initial has bit 5 clear. If every
byte in a 64-byte block has that bit set, no branch can begin there.
This quick check runs at the beginning of a search. The full prefix
filter handles any remaining input.

The initials of `Tom|Sawyer|Huckleberry|Finn` fit between `F` and `T`.
Subtracting the lowest initial gives a table index. NEON lookup zeros
out-of-range lanes. AVX2 uses unsigned saturating addition of 112 to
set the shuffle's reject bit for indices above 15, preserving the low
nibble of valid indices. A second lookup checks the next low nibble.
The scanner combines two vectors before testing for zero, covering 32
starts on ARM64 or 64 on AVX2. Positive blocks still go through the
ordered verifier. Testing the first byte alone admitted too many
candidates in the prose pilot.

**Multiple prefixes.** The branches in `Sher[a-z]+|Hol[a-z]+` share a
trailing class. Blocks containing neither initial can be rejected together.
After finding an initial, the engine tests prefixes in source order and
consumes at least one trailing character. The old timing similarity between
static and dynamic alone could not identify this path. The trace provides
a direct check.

**Suffix verification.** In the dynamic `[a-zA-Z]+ing` search,
three equality masks identify exact suffixes. The first eligible suffix
fixes the run containing the leftmost start. A byte table finds its left
boundary. A forward pass through the rest of that run remembers the
last valid ending, including overlaps. This preserves greediness on
`singing` and `[ab]+aba` on `abababa`. The iterator reuses unconsumed
lanes for later runs. Static iteration uses the same loop after its
first match. The static one-shot probe still uses the final-byte search. The bounded form checks the right delimiter and looks back
at most 12 letters before testing the left delimiter.

**Short inputs.** The 51-byte single-letter case and the 58-byte
alphabet case both end on the final byte. AVX2 checks the first and
last 32 bytes without reading outside the subject. For longer needles
up to 32 bytes, two 16-byte comparisons cover the full candidate.
A lone byte in a 16–31 byte tail uses overlapping SSE2 loads.
On ARM64, a short input with a long literal takes a different path.
NEON checks 16 possible final-byte positions at a time. Only the
surviving starts reach the complete literal check.
Constructing the dynamic match directly from the whole-match span
also cut time on these inputs. An early pilot that changed the byte
scan alone saved only about 1 ns on the single-letter case.

**Repeated classes.** The `words` workload scans `\w+` over the Sherlock
text. The static matcher precomputes one membership flag per possible
byte. This trades 256 flags per instantiated run for a direct indexed
load instead of a variable shift on each byte. On AVX2, static iteration
of an ASCII class with a greedy `+` can classify 32 bytes at once.
The byte ending the previous run is a known separator. The scanner
skips it, counts leading nonmembers in the remaining lanes, then
counts consecutive members. It carries an open run into the next
block when needed. High bytes never count as members in this plan.
The dynamic iterator can reuse the whole-match span for non-empty runs. If the run may be empty,
the iterator still checks the end position for a final empty match.

**Full matches.** Enlarging the candidate filter also changed inlining.
Apple Clang emitted an out-of-line `Fixed::locate` in the first integrated
build. Date validation and capture extraction slowed down even though
neither needs to search. A separate length check and fixed-position
verifier now handle static full matches. Inlining the capture offset
writes lets the compiler pass slices directly to the caller.

For static identifiers on x86, the scanner checks the first and last
16 bytes of short class runs together. The OR of the rejection masks
flags any byte outside the class. The dynamic path keeps its original
loop because combining these checks slowed its pilot.

A class with two members uses two equality tests. For `[abcdw]`, GCC
previously used 128-bit shuffles on five full vectors before the last
byte of the 81-byte input. The new AVX2 path handles the first 64 bytes
with two 256-bit vectors. The final load starts at offset 49. Only its
last 17 lanes count. On ARM64, the dynamic scanner can skip 64 bytes
when all four NEON lookup results reject every input byte. A possible
match restarts ordered checking in the same block. The static scanner
can store a class spanning at most 32 byte values in two table registers.
Subtracting the smallest class member yields a NEON lookup index.
Entries beyond the active band reject the input byte.

**Lazy DFA.** Ordered instruction subsets retain a mapping of start offsets
across transitions. A cache hit needs the byte class, an edge lookup and
offset propagation. In the ARM probe a halfword load (`ldrh`) selects the
cached edge and indexed loads recover the starts. The [earlier trace](pre-pair-trace.csv)
recorded 40,688 new edges across 768 independent searches for quotes.
Skipping to either possible opening byte in the fresh start state still
leaves the DFA processing each potential quoted span. The current bounded
scanner bypasses that work.

The IPv4 expression begins with alternatives whose union is `[0-9]`.
Widening the digit scan to 64 bytes slowed the first ARM64 pilot.
Instead the lazy DFA checks whether every path must pass through the
same delimiter outside its initial class within four consumed bytes.
On this input, every branch requires a dot after one to three digits.
Searching for the dot and backing up by at most three digits rules out
isolated numbers. The ordered DFA verifies all surviving candidates.
The proof is bounded and falls back to the normal start scan if a path
cannot be resolved. Byte transitions fell from
[184,602](41a4425-trace.csv) to [16,753](trace.csv). These counts
exclude bytes read by the delimiter search.

The timing changes combine multiple optimizations. No hardware counters
were recorded, so these observations cannot assign a percentage of cycles
to an individual instruction, cache misses or branch mispredictions.

## Reproduce the probes

```sh
clang++ -std=c++20 -O3 -mcpu=native -Iinclude -S bench/rebar/probes.cc -o build/arm.s
g++ -std=c++20 -O3 -march=native -Iinclude -S bench/rebar/probes.cc -o build/intel.s
```

Use the command for the corresponding host. Inspect the called template
specializations as well as the wrapper functions. See the
[reproduction guide](../../bench/rebar/README.md) for the separate trace.

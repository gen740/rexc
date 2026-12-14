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

## Results since e1bfe14

The static matcher led CTRE on all 17 workloads on both hosts. Dynamic
search led 42 of 50 cases on ARM64 and 38 of 50 on x86-64. The two
hosts produced identical operation counts in the untimed trace. See
[all before and after timings](#assembly) for the full comparison.

- **Largest remaining gaps.** The two anchored literal misses took up to
  1.34× the time of RE2 on ARM64 and 1.25× on x86-64. Both misses were
  slower than the previous build. On x86-64, `easy0-32` finished within
  1% of Rust regex and `no-match-uncommon` within 2% of RE2.
- **Regressions.** The Intel Near misses microbenchmark rose from 740 to
  894 ns for static search and by 18% for dynamic search. On ARM64,
  static `shing` and `the-lower` took about 12% longer. The measurements
  include code layout and run-to-run variation. They do not isolate a
  single cause for these changes.

## What the original path paid per transition

[Runner::visit](../../include/rexc/detail/run.hh) checks a per-position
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

**Two-byte filters.** The first byte of both `aqj` and `aei` is common in
English prose. Testing the first and last bytes at the same time leaves
only candidate windows with both bytes in the right positions. The middle
byte must still match. This can help on a dense first byte and do extra
work when a single byte would have been selective enough.

The ARM64 loop combines four 16-byte blocks before testing whether any
candidate survived. Clang emits `cmeq.16b` for both streams, `and.16b`
for each pair and `orr.16b` to combine the masks. A single `umaxv.16b`
then tests all 64 starts. The scanner rechecks a positive block in order
to recover the earliest possible start. On x86-64 the scanner first calls the library's
single-byte search. A miss ends the search. A nearby hit with a mismatched
second byte switches the rest of the scan to paired comparisons. GCC emits two
`vpcmpeqb` instructions, `vpand` and `vpmovmskb` for 32 candidate positions.
The `easy0` cases measure the cost of the filter when the first byte is rare.
A nearby false hit can mislead this heuristic. In revision 5f70412 the dynamic
`no-match-uncommon` case on Intel took 1.63 times its previous median.

**Adaptive three-byte scans.** On `aei`, an `a` and an `i` two bytes apart
can cause unnecessary verifier calls. A rejected pair in the first 512
candidate positions enables an extra comparison for the mandatory middle
byte. Both native paths reduce 64 candidate starts at a time. On ARM64,
a short initial probe also checks all three bytes together. Unconditional
three-stream scans slowed the ARM64 `aqj` and `the` pilots.

The Intel `zqj` pilot favored the system byte search over an explicit
two-vector AVX2 byte scan. Once the first candidate lies at least 64 bytes
away, the search keeps checking isolated initials until two consecutive
gaps are shorter than 16 bytes. This policy still allows the paired scan
to take over if a sparse prefix leads into dense text.

**Folded pairs.** For `(?i)Sherlock`, the scanner folds the first and last
bytes with `0x20` and checks both positions together. This transformation
only applies to exact ASCII upper/lower pairs. The normal verifier checks
the complete window, including punctuation and non-ASCII bytes. In the
`folded` probe, Apple Clang emits `movi.16b` with 32 once, then `orr.16b`
before each `cmeq.16b`. GCC uses `vpor` on the two input streams, combines
the `vpcmpeqb` results with `vpand` and reads the lane mask with
`vpmovmskb`.

**Fixed windows with captures.** The [release trace](v0.1.0-trace.csv)
recorded two Thompson visits for an anchored miss and thirteen for a hit.
The non-match already stopped at position zero. The new path avoids
setting up the general runner. It rejects later offsets and checks a
mandatory byte before running the DFA on one four-byte window.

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
skip the store of branch masks when there are no hits. The AVX2 loop
ends its candidate check with these instructions.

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
With two distinct initials, a pair of equality comparisons
and an OR avoid the cost of the four lookups. These simpler paths also
preserve branch order.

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

**Suffix verification.** For `[a-zA-Z]+ing`, the ARM probe calls
`_memchr` for the last byte and `_memcmp` to check the literal. It rewinds
within the class and chooses the last valid suffix in that run. This keeps
the match greedy even for repeated or overlapping suffixes. For the bounded
variant the two delimiters are disjoint from the repeated class. The scanner
checks the right delimiter and looks back at most 12 letters before testing
the left delimiter.

**Short inputs.** The earlier ARM64 `count_dynamic` probe reserved
352 bytes of stack and called `Regex::run` and the iterator increment
out of line. Inlining the iterator operations lets the short path
reuse its existing whole-match slot. The new wrapper reserves 544 bytes
and calls `scan_simple` or the general matcher, then `Regex::advance`.
The benefit comes from skipping work on each iteration despite the larger
stack frame. For a final match ending exactly at
the end of the subject, a non-empty literal or class needs no second
search. Nullable patterns still use the general iteration rules.

**Repeated classes.** The `words` workload scans `\w+` over the Sherlock
text. The static matcher precomputes one membership flag per possible
byte. This trades 256 flags per instantiated run for a direct indexed
load instead of a variable shift on each byte. The dynamic iterator can
reuse the whole-match span for non-empty runs. If the run may be empty,
the iterator still checks the end position for a final empty match.

**Full matches.** Enlarging the candidate filter also changed inlining.
Apple Clang emitted an out-of-line `Fixed::locate` in the first integrated
build. Date validation and capture extraction slowed down even though
neither needs to search. A separate length check and fixed-position
verifier now handle static full matches. Inlining the capture offset
writes lets the compiler pass slices directly to the caller.

A class with two members uses two equality tests. For `[abcdw]`, GCC
previously used 128-bit shuffles on five full vectors before the last
byte of the 81-byte input. The new AVX2 path handles the first 64 bytes
with two 256-bit vectors. The final 17 bytes use the existing narrow
and scalar paths. Non-ASCII candidates undergo full membership checks.

**Lazy DFA.** Ordered instruction subsets retain a mapping of start offsets
across transitions. A cache hit needs the byte class, an edge lookup and
offset propagation. In the ARM probe a halfword load (`ldrh`) selects the
cached edge and indexed loads recover the starts. The [earlier trace](pre-pair-trace.csv)
recorded 40,688 new edges across 768 independent searches for quotes.
Skipping to either possible opening byte in the fresh start state still
leaves the DFA processing each potential quoted span. The current bounded
scanner bypasses that work.

The IPv4 expression starts with several alternatives. Their union is
`[0-9]`. In revision `3a25ec3` the scanner was defined after its SIMD
feature macros had been undefined, so it checked this range one byte at
a time. Moving the helper next to the other vector scans enables a 16-byte
range check in the initial state. Apple Clang emits `sub.16b` and
`cmhs.16b`. GCC uses `vpsubb`, `vpsubusb` and a comparison against zero.
Only after rejecting at least one byte can
it discard every older offset. The ordered DFA still resolves ambiguous
octets and selects the match. The trace counts 184,602 byte transitions
after skipping, down from 6,839,415 in the tagged release. This counts
DFA steps, not the number of bytes loaded by SIMD.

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

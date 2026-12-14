# Search bottlenecks on ARM64 and x86-64

The [report](index.html#external) shows current timings. See [search changes](#assembly) and [historical baselines](#history) for before-and-after measurements. The snippets below are
selected instructions from the [compiler probes](../../bench/rebar/probes.cc).
The probes use the public APIs and the same patterns as the extraction tests.
The comparison uses Apple Clang 21 on M3 Max and GCC 15.2 on i9-9880H.
These are compiler-generated search paths. The native DFA emitter specializes
full-match tests and some fixed-width candidates. Its presence alone does
not explain a search result.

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
| quotes | 6,677,976 | 0 | Lazy DFA |
| ip | 48,107,780 | 0 | Lazy DFA |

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

**Single character classes.** This case already used a fixed-width loop.
The updated scanner skips 16 bytes when every byte fails the class test.
On ARM, two `tbl.16b` instructions look up the low and high nibbles.
On Intel, GCC generated the following sequence in `one_class`.

```asm
vpshufb    %xmm0, %xmm4, %xmm0
vpshufb    %xmm1, %xmm5, %xmm1
vpand      %xmm1, %xmm0, %xmm0
vpcmpeqb   %xmm3, %xmm0, %xmm0
vpmovmskb  %xmm0, %eax
testl      %eax, %eax
jne        .L246
addq       $16, %rdx
```

CTRE still edged out rexc on the Intel 81-byte match-class case. There
are only five full vectors before the final byte. Loop setup and the scalar
tail remain relevant on such small inputs.

**Lazy DFA.** Ordered instruction subsets retain a mapping of start offsets
across transitions. A cache hit needs the byte class, an edge lookup and
offset propagation. In the ARM probe a halfword load (`ldrh`) selects the
cached edge and indexed loads recover the starts. The quote workload still
builds 40,688 edges across 768 independent searches. IPv4 builds 720 across
six. Reusing the cache across iterations is a potential improvement for
dense workloads. The source-code grep case still uses the general matcher
for captures and makes 260,548,077 visits.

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

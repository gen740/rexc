# Search bottlenecks on ARM64 and x86-64

The biggest savings came from skipping impossible matches before copying
capture offsets. The [compiler probes](probes.cc) show
how the generated code changed. We did not collect hardware counters, so
we cannot assign a timing gain to any single instruction.

## Results since 41a4425

On the [byte subset](../../docs/benchmarks/external-cases.csv), `2987a6c` led all 50 dynamic
and 17 static cases on both hosts. These results cover only that subset.

| Host | Workload | Before | After |
| --- | --- | ---: | ---: |
| M3 Max | ing | 6.03 ms | 3.05 ms |
| M3 Max | ip | 1.84 ms | 1.09 ms |
| Core i9 | before-after-holmes | 65.3 µs | 28.1 µs |
| Core i9 | easy0-32 | 38.9 ns | 23.8 ns |

**Regressions above 5%.** Four paired cases slowed on ARM64
(`name-alt4`, `the-lower`, `name-holmes`, `simplified-short`) and one
on Intel (`long-needle2`). Separate, unpaired microbenchmarks showed five
slowdowns on ARM64 and three on Intel.

Run `python3 -B bench/comparison/report.py --history` for the historical tables.

## What the original path paid per transition

[Runner::visit](../../include/rexc/detail/engine/run.hh) checks for duplicate
states and follows branches in priority order. On a hit it can copy offsets
even for group zero alone. Direct scans skip that copy and the general
runner’s stack frame.

<details markdown="1">
<summary>Email probe · ARM64 and x86-64 instructions</summary>

Apple Clang 21 on M3 Max computes the register bank address before calling
`memmove`.

```asm
mul     x10, x10, x8
add     x0, x9, x10, lsl #3
lsl     x2, x8, #3
mov     x1, x20
bl      _memmove
```

GCC 15.2 on Core i9 emits a similar copy in the dynamic fallback.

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

The sequence scanner can also skip nine 16-byte zero stores when it proves
that every capture slot will be written.

</details>

## Why the three extraction cases improved

| Input | Candidate check | Work avoided |
| --- | --- | --- |
| Email | Find `@`, then verify the domain before walking backwards. | Repeated scans of the local part |
| URL | Check for two slashes after the colon. | Full verification of malformed prefixes |
| Access log | Record field offsets at unambiguous delimiters. | Copying capture registers between threads |

For the Rebar email pattern, all 92 matches survived. NFA visits fell from
[20,539](../../docs/benchmarks/e1bfe14-trace.csv) to [zero](../../docs/benchmarks/trace.csv), and register copies from
7,755 to zero. The synthetic email test uses different inputs and syntax.

## Search plans and remaining costs

The [previous](../../docs/benchmarks/pre-lazy-trace.csv) and [current](../../docs/benchmarks/trace.csv) traces count
Thompson visits, including duplicates. Zero means the search bypassed that
runner. Lazy DFA construction and scanning still cost time.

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

<details markdown="1">
<summary>Literal filters · sparse, frequent and case-insensitive text</summary>

For `aqj`, checking `q` and `j` rejects more candidates than starting at
`a`. NEON combines four 16-byte blocks with `orr.16b` and tests them with
`umaxv.16b`. AVX2 combines two 32-byte blocks with `vpor` and
`vpmovmskb`. A positive block retains its mask for the next match.

For `aei`, checking three streams unconditionally cost more on ARM64.
The scanner tests the first pair at both alignments and verifies the last
byte only on hits. For `(?i)Twain`, the filter folds ASCII `T` and `w`
with `0x20` before comparing. The verifier checks the complete window.

Short inputs use overlapping loads within the buffer. In the single-letter
probe, changing only the byte scan saved about 1 ns. Constructing the match
directly from the span reduced the remaining overhead.

</details>

<details markdown="1">
<summary>Alternatives · NEON and AVX2 masks</summary>

For `name-alt3`, each of seven branches has one bit. Four table lookups
intersect the nibbles of two adjacent bytes. For example, `Sh` leaves only
`Sherlock`. The first matching lane wins, with source order breaking ties.

Clang uses `tbl.16b` across 16 starts. GCC uses `vpshufb` across 32.
The AVX2 probe skips storing the masks when the block has no candidates.

```asm
vpand      %ymm1, %ymm0, %ymm0
vpcmpeqb   %ymm3, %ymm0, %ymm1
vpmovmskb  %ymm1, %eax
xorl       $-1, %eax
movl       %eax, 88(%rsp)
je         .L221
vmovdqa    %ymm0, 128(%rsp)
```

With a shared initial, as in `Sherlock|Street`, one byte scan suffices.
For two different initials, `vpcmpeqw` compares pairs at even and odd
starts. A 64-byte block of lowercase ASCII can also rule out all
uppercase initials in the Bare tags workload.

</details>

<details markdown="1">
<summary>Anchors, captures and false positives</summary>

The [release trace](../../docs/benchmarks/v0.1.0-trace.csv) counted two Thompson visits on an
anchored miss. Checking the length and first byte before constructing
a range avoids both. In `quick`, all four branches require `A` at offsets
zero and three. Filtering there cut 260,548,077 visits to zero. The DFA
still verifies the prefix and the 16-byte tail.

For `ERROR-[0-9]{4}`, AVX2 intersects four shifted digit masks so
`ERROR-12x4` fails early. Checking every vector slowed sparse logs, so a
byte search first locates a candidate window.

For `Sherlock\s+Holmes`, neither literal overlaps the whitespace run.
The scanner can verify both sides without revisiting the same whitespace.
For `.bc(d|e)*$`, a reverse scan finds the unique boundary after `c`.
Only the final repetition supplies the capture.

</details>

<details markdown="1">
<summary>Lazy DFA · quotes and IPv4</summary>

The [earlier trace](../../docs/benchmarks/pre-pair-trace.csv) recorded 40,688 new DFA edges
across 768 searches for quotes. Checking backwards from a closing
delimiter bounds the work per candidate.

For IPv4, a wider digit scan slowed the first ARM64 trial. Every branch
needs a dot after one to three digits, so the scanner finds dots and
backs up at most three digits. DFA transitions fell from
[184,602](../../docs/benchmarks/41a4425-trace.csv) to [16,753](../../docs/benchmarks/trace.csv). This count excludes
bytes read by the delimiter scan.

</details>

## Reproduce the probes

```sh
clang++ -std=c++20 -O3 -mcpu=native -Iinclude -S bench/rebar/probes.cc -o build/arm.s
g++ -std=c++20 -O3 -march=native -Iinclude -S bench/rebar/probes.cc -o build/intel.s
```

Use the command for the corresponding host. Inspect the called template
specializations as well as the wrapper functions. See the
[reproduction guide](README.md) for the separate trace.

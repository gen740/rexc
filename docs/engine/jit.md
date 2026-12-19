# Native code and experiments

## When does JIT pay off?

For one-off checks, try `rexc::compile(pattern, rexc::no_jit)`. For repeated
matches, compare the extra compile time with the saving per call.

In the `2987a6c` date test, JIT recovered its cost after about 525 successful
matches on [ARM64](../benchmarks/cost.csv) or 424 on
[x86-64](../benchmarks/x86-cost.csv). The identifier test used the same
SIMD path in both modes.

## Code generation

- **JIT.** On macOS and Linux with little-endian
  [AArch64](../../include/rexc/detail/jit/jit_arm64.hh) or
  [x86-64](../../include/rexc/detail/jit/jit_x86.hh), emitters patch local branches
  before publishing an image. Direct plans and small DFAs use a 2 KiB
  stack buffer for code. Larger DFAs use a temporary heap buffer. The
  [shared code slab](../../include/rexc/detail/jit/jit.hh) reserves 16 MiB of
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
  Literal, class and some capture scans work without a full-match verifier.
  For these plans, the first full test or JIT status query can build it
  once across all copies. Sampling code size does not trigger compilation.
  A zero-width direct pattern tests the input length without requesting
  native code. For selected cyclic patterns the search plan builds only
  the byte classes. The verifier can later build a full transition table
  on a private copy of the graph. Fixed suffixes, deterministic runs
  with a delimiter and some cyclic captures with lazy quantifiers can
  defer this table too. For bounded whole matches, the compiler records
  the width limits so search can reject impossible lengths immediately.
  To measure a one-shot check, time `compile()` and the first `test()` together.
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

## Native cycles

Dynamic searches can also share [native cycle verifiers](../../include/rexc/detail/jit/hot.hh).
Every eighth visit to a state can trigger a check for a repeating cycle
of one to four byte classes, including multibyte UTF-8 paths. A cycle
must stay outside accepting paths and preserve inherited start offsets.
Fresh starts are reconstructed relative to the final complete cycle.
A partial cycle returns to ordinary transitions. The first publication
may allocate memory. A compiled expression caches up to 16 immutable
kernels across threads. Cache collisions and unavailable native slots
leave the ordinary lazy transitions in use. Bounded acyclic programs
skip the hot-state checks.

The [search driver](../../bench/research/search.cc) measures warm calls with
one late match after a long repeating path. The UTF-8 case includes
validation. These [seven-batch medians](../../bench/research/README.md)
measure cycle skipping on synthetic inputs near 128 KiB. They exclude
compilation and the first publication of each kernel.

| Input | M3 Max portable | M3 Max automatic | Core i9 portable | Core i9 automatic |
| --- | ---: | ---: | ---: | ---: |
| Repeated ASCII bytes | 441 µs | 36.8 µs | 773 µs | 88.1 µs |
| Repeated three-byte kana | 745 µs | 173 µs | 1,127 µs | 268 µs |

## Experiments

These warm medians use synthetic inputs on M3 Max and Core i9-9880H.
They are separate from the [Rebar results](../benchmarks/full.html).
The [drivers and raw results](../../bench/research/README.md) include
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

## SIMD loops

The [lazy DFA](../../include/rexc/detail/experimental/loop.hh) builds a 256-bit
self-loop set for each visited state.
Two nibble lookups test 16 bytes at once. This is safe for boolean
acceptance because skipping a loop preserves the state including any word
boundary context. The original hot-state experiment emitted scalar machine code on
the eighth loop visit. SIMD won on long runs and the default engine won
on the 11-byte input, so the experimental full-match loop cache uses SIMD.
The [dynamic search cycle verifier](jit.md#native-cycles) tracks start offsets separately.

## Tagged compilation

The [tagged compiler](../../include/rexc/detail/jit/tagged.hh) writes
capture positions at deterministic transition boundaries. Its
[kernels](../../include/rexc/detail/jit/jit_kernel.hh) share page
protection and cache flushing with the main JIT. A disjoint delimiter
proves when to leave a greedy or lazy byte loop. For a lazy loop the
exit must require a byte outside the loop class. An earlier exit would
fail at that byte, so consuming the entire run preserves priority. A
trailing lazy loop can consume the entire run when an explicit end
anchor requires it. Prefix matching keeps the original lazy behavior.
Ambiguous tag histories and arbitrary alternatives are outside this subset.

## Parallel transitions and dictionaries

The [chunk engine](../../include/rexc/detail/experimental/parallel.hh) computes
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

# Engine and memory use

Static and dynamic patterns share [syntax handling](../include/rexc/detail/compiler.hh).
Static patterns use C++20 constant evaluation to determine array sizes.

- **Full-match tests.** `test` uses a DFA with a transition table compressed
  by character class. For short, fixed-width static patterns, the compiler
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
- **JIT.** On macOS and Linux with little-endian AArch64 or
  [x86-64](../include/rexc/detail/x86.hh), the
  [emitter](../include/rexc/detail/jit.hh) writes instruction templates directly
  into a writable buffer, patches branches with stack storage and changes the
  mapping to read/execute before publishing the function. Literal runs use
  8-, 4-, 2- and 1-byte loads after a length check. The engine can reuse one
  idle 16 KiB mapping. Active expressions keep their code until the last
  shared owner releases it.
- **Dispatch.** `re->jit_enabled()` reports whether native code is available.
  `re->code_size()` reports emitted bytes, or zero without a JIT image.
  Fixed-width searches filter candidates before invoking the native check.
  Capture views use precomputed offsets. Specialized scans can take precedence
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
  highest-priority path reaching each instruction. For a fixed pattern, a
  single match or search takes linear time in the input length. Specialized
  [scans](../include/rexc/detail/scan.hh) handle fixed-width sequences and
  runs of a single character class. Fixed paths can skip to a required
  literal byte. Literal alternatives with a shared final byte search for
  that byte first, then resolve matches by start position and source order.
  Without a shared suffix, eligible alternatives can skip blocks that contain
  no possible initial byte.
- **Allocation.** Static matching requires no heap allocation. After compilation,
  dynamic patterns store up to eight capture groups inline. With nine or more
  groups, ordinary matches and `find_all` use heap storage. For repeated
  searches, declare `rexc::Captures caps;` outside the loop and call
  `re->search(text, caps)` to reuse the storage. **Consume each result
  before reusing or destroying `caps`.**

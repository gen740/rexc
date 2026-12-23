# Compilation and memory

All headers use the same [borrowed view](../../include/rexc/detail/base/view.hh)
and [storage primitives](../../include/rexc/detail/base/storage.hh). The byte
and Unicode compilers share a [parser](../../include/rexc/detail/core/parser.hh).
Runtime errors carry the offset and reason back to `compile()` without unwinding.
Static patterns use transient C++20 allocations during constant evaluation.

The static and dynamic compilers in `rexc::bytes` use a common
[program representation](../../include/rexc/detail/compiler/program.hh).
The [static plan](../../include/rexc/detail/compiler/static_plan.hh) uses C++20 constant
evaluation to build the program once per pattern in a translation unit.
A bounded intermediate holds the result after the compiler's temporary vectors
are destroyed. The compiler writes DFA transitions directly into that storage.
For patterns without word boundaries, each active byte instruction adds its
destination only to the classes it accepts. Patterns with word boundaries
use the runtime compiler's per-class traversal to account for left and right
context. Only the used entries go into the final arrays. The
[runtime plan](../../include/rexc/detail/compiler/compiled.hh) owns the compiled program, search filters and native code.

For dynamic byte patterns with up to 64 instructions, one machine word
holds the active set. Each byte class selects the instructions that can
consume it. A shift advances adjacent successors and explicit jumps handle
the rest. For `\b` and `\B`, the compiler keeps separate destinations for
word and non-word bytes, even when the instruction sets coincide.

## Allocation

Copies of a runtime regex share the compiled plan. In byte mode, the plan
stores names for capture slots 1–3 inline. A named group beyond slot 3
grows the name table. Unnamed groups only increment a counter.
Alternative lists, one-pass tables and other optional plans allocate
storage only when selected.

The [allocation tests](../../tests/allocations.cc) check the bytes requested
for small patterns. The [memory benchmark](../benchmarks/full.html#memory)
also includes allocator rounding, the adapter and caches retained after use.

The parser and dictionary share one table for literal bytes. Keyword and
boundary checks share another for ASCII word bytes. Both tables start on
128-byte boundaries, so preceding constants cannot push them across an
extra 64- or 128-byte cache line. This requires no linker options and
adds no padding to individual regex objects.

Static byte matching needs no heap allocation. Dynamic matches hold up to
eight user groups inline. Larger capture sets can require heap storage.
For repeated byte searches, declare `rexc::bytes::Captures caps;` outside
the loop and call `re->search(text, caps)`. Consume each borrowed result
before reusing or destroying `caps`.

The compact dynamic Thompson runner keeps up to 512 words of capture scratch
on the stack. Its Boolean fallback skips capture saves and reserves two
offsets per instruction in each of two banks, up to 1,024 words in total.
The byte and Unicode worklist engines use up to 256 stack words when no
reusable buffer fits. Larger worklists use heap storage.

## Byte plans

- **Static fallback.** The compiler limits both the number of eager DFA
  states and the work spent on their character classes and active instructions.
  When either budget runs out, the ordered Thompson program remains available.
  The same path handles multiline anchors and programs above 256 instructions
  or 32 captures. Each consuming instruction enqueues at most once at a
  given position. All threads see the same input byte. For large programs
  the compiler can therefore size the capture banks using the maximum
  overlap of byte classes. Both banks together use four offsets per thread
  per group, including group zero. See [compilation limits](../api.md#compilation-limits).
- **Static search at runtime.** The [static search plans](../../include/rexc/detail/engine/static_search.hh)
  specialize the frozen byte graph. For large alternatives of literals,
  the first byte selects an ordered list of possible branches. A branch
  may have a whole-word capture or a final greedy repeated byte. Alternatives
  of fixed runs over the same class use a table from available length to
  the first eligible branch. Both plans preserve source priority even when
  a shorter branch precedes a longer one.
- **Anchors and alternatives.** An end anchor after a leading class loop
  and a fixed suffix allows verification from the end. A fixed anchored
  prefix followed by a greedy class can use a direct literal comparison.
  Static and dynamic searches share the [branch filters](../../include/rexc/detail/scan/branch_filter.hh)
  and [bounded prefix scanner](../../include/rexc/detail/scan/choice_window.hh).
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

## Full matches

- **Full-match tests.** A straight sequence of byte predicates can test
  the input directly. Branching programs can use a DFA with one column per
  character class. When a separate scanner already proves the match span,
  the first full test or JIT status query can build the verifier on demand.
  For word boundaries the DFA remembers whether the
  previous byte was a word character. It resolves assertions using that bit
  and the next byte, treating both input edges as non-word context.
  For short, fixed-width static patterns, the compiler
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
  dynamic engines share this [span calculation](../../include/rexc/detail/engine/span.hh)
  and a [field scanner](../../include/rexc/detail/engine/chain.hh) for deterministic
  repetitions. A field may end at a required disjoint delimiter. Ambiguous
  boundaries retain the ordered matching path.

## Runtime compilation

- **Direct compilation.** For simple dynamic patterns, a bounded
  [parser](../../include/rexc/detail/engine/direct.hh) tracks open groups on the stack
  and skips the syntax tree, NFA and DFA. It accepts fixed sequences of up
  to 64 bytes made of literals, contiguous byte ranges, exact byte repeats,
  optional outer anchors and up to eight captures. It also handles a single
  contiguous class with `+` or `*`. The source limit for this optimization
  is 120 bytes. Other patterns use the general compiler.
- **Deferred construction.** For eligible captured byte patterns with
  a mandatory separator, the compiler keeps the lowered graph and a
  [separator check](search.md#dynamic-search-results). When possible,
  an ordered scan extracts captures directly. Otherwise the first span
  search builds the DFA. Calling only `contains()` builds neither that
  DFA nor a native full-match verifier.
- **Shared predicates.** Repeated Unicode atoms can reuse normalized ranges
  within one parse. The cache checks both the spelling and active flags.
  A branch that merges classes copies a shared set before changing it.
  For longer byte patterns the compiler checks up to four cache entries
  for an identical 256-bit predicate. On a collision it can still search
  the full list.
- **Counted repeats.** For a compound body such as `(ab|cd){8,20}`,
  the dynamic compiler emits the body once and copies its instructions.
  Each copy moves internal jumps and redirects exits to its continuation.
  Capture numbers and predicate IDs stay fixed. All copies count toward
  the expansion limit.
- **Large programs.** The parser groups long runs of literal bytes and
  balances long dynamic concatenations and alternatives. Raw literals of
  256 bytes or more use a Knuth–Morris–Pratt prefix table. Other dynamic
  patterns above 256 instructions or 2,048 DFA states use the
  [large-program matcher](../../include/rexc/detail/engine/large.hh). It checks
  straight paths directly and runs branching paths with an explicit
  worklist. Each instruction enters the closure at most once per position.

## Dynamic planning

Byte and Unicode programs share graph facts, mandatory witnesses and
selection of keyword, token and ordered engines. The Unicode planner projects
predicates onto ASCII only where a scalar fallback remains available. Byte
width and adjacent-byte proofs apply only to byte programs.

For capture-free byte searches, the compiler picks a single `ScanKind`.
One-shot searches and range iteration share the same scan routine.
A range keeps its own SIMD cursor to reuse pending candidates across
matches. The general path handles empty matches and capture extraction.

The [planner](../../include/rexc/detail/compiler/planner.hh) separates three decisions.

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
if a shorter prefix wins the search. Two unequal literals of at least two
bytes take this path directly. Equal widths and single-byte branches
remain eligible for a separate batch scan.

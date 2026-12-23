# Engine and memory use

Use `rexc::regex<"...">` when the pattern is known at build time. For a
runtime pattern, call `rexc::compile` once and reuse the result. Both APIs
return views into the original input. Keep it alive and unchanged.

## How matching works

For `ERROR-\d{4}`, a search can skip straight to a candidate literal and
check the four digits there. A pattern with overlapping alternatives may
need several possible paths. The ordered Thompson matcher keeps the
highest-priority path at each instruction and input position. This keeps a
single search linear in input length for a fixed pattern.

Unicode is the default. When byte operations preserve the pattern's
meaning, the engine can use them even on UTF-8 input. Use
[byte mode](api.md#byte-mode) to treat each byte as a separate character.

## Where memory goes

| Operation | Storage |
| --- | --- |
| Static byte matching | The compiled tables are fixed. Matching uses stack space without heap allocation. |
| Runtime compilation | The compiled pattern owns its program, filters and any native code. Copies share the plan. |
| Searching | Small byte programs use stack scratch space. Large worklists, Unicode matching and lazy caches can allocate. |
| Reading captures | A dynamic match holds group zero and eight user groups inline. Larger results can allocate. |

For repeated searches, [reuse a capture buffer](api.md#reusing-capture-storage).
Unicode matches own their slots. Byte matches can borrow the buffer, so
read their groups before using it again.

On Apple M3 Max, rexc retained a median of **2,800 bytes** per runtime
regex after three scans. The same 242 workloads used 480 bytes with
PCRE2-JIT, 10,392 with RE2 and 18,592 with Rust regex. These figures
include search caches and exclude executable mappings.
[Compare heap use and JIT code size by workload](benchmarks/full.html#memory).

## Implementation guides

| Topic | What to look for |
| --- | --- |
| [Compilation and memory](engine/compilation.md) | Stack sizes, allocation and planning budgets |
| [Search filters](engine/search.md) | Prefixes, suffixes and SIMD scans |
| [Lazy DFA](engine/dfa.md) | Transition caches and reverse search |
| [Iteration and captures](engine/captures.md) | Empty matches, counting and group offsets |
| [Repetition](engine/stress.md) | Nested loops and repeated input |
| [Unicode](engine/unicode.md) | UTF-8 lowering and word boundaries |
| [Dictionaries](engine/sets.md) | Large alternatives and token recognition |
| [JIT and experiments](engine/jit.md) | Native code generation and measurements |

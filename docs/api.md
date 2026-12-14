# API reference

Compile with C++20. Include [`<rexc/rexc.hh>`](../include/rexc/rexc.hh)
for both static and dynamic patterns. If you only use fixed patterns,
[`<rexc/static.hh>`](../include/rexc/static.hh) skips the runtime compiler
wrapper and JIT headers. Both headers provide the same static API.

All inputs are `std::string_view` values. Offsets and lengths count bytes.

## Creating a pattern

- **Static** — `rexc::regex<"pattern">` is an inline constexpr variable of
  type `rexc::StaticRegex<"pattern">`. Invalid patterns fail during constant
  evaluation. Matching and capture lookup can run at compile time.
- **Dynamic** — `rexc::compile(pattern, backend)` returns a `rexc::Result`.
  Check it with `if (re)` before using `*re` or `re->`. On failure,
  `re.error()` returns a `rexc::Error` with a byte offset and diagnostic.
  Copying a compiled `rexc::Regex` shares the compiled program.
- **Backend** — `rexc::Backend::automatic` is the default. It attempts
  native code generation when supported. `rexc::Backend::portable` skips
  generation and keeps eligible SIMD scans. `re->jit_enabled()` indicates
  whether native code exists. `re->code_size()` totals the published instructions
  across the full-match verifier, tagged scanner and hot search loops. It may
  grow during searches. Specialized SIMD scans can take precedence over JIT.

### JIT status

`re->jit_status()` returns a `rexc::JitStatus`. A successful compilation
always gives you a usable expression. If native generation fails, matching
continues with the portable backend.

| Status | Meaning |
| --- | --- |
| `ready` | The expression owns executable code. |
| `disabled` | The caller requested the portable backend. |
| `unsupported` | The build, target or program has no applicable native backend. |
| `allocation_failed` | A writable code mapping was unavailable. |
| `emission_failed` | The emitter could not encode the program within its limits. |
| `protection_failed` | The OS refused the transition to executable memory. |

### Compile a runtime pattern

```cpp
#include <iostream>
#include <rexc/rexc.hh>

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  auto re = rexc::compile(argv[1], rexc::Backend::portable);
  if (!re) {
    auto err = re.error();
    std::cerr << err.offset << ": " << err.detail << '\n';
    return 2;
  }
  for (auto m : re->find_all(argv[2])) std::cout << m.view() << '\n';
}
```

## Matching

Use the same operations with a static pattern or a dynamically compiled one.
In the table, `re` is either a `rexc::regex<...>` object or the dereferenced
result of a successful call to `rexc::compile`.

| Operation | Result |
| --- | --- |
| `re.match(s)` | A match covering the entire input |
| `re.prefix(s)` | A match starting at the first byte |
| `re.search(s)` | The leftmost match |
| `re.search_from(s, offset)` | Start searching at a byte offset, keeping anchors relative to the original input |
| `re.capture_count()` | Number of capturing groups, excluding group 0 |
| `re.find_all(s)` | An input range of non-overlapping matches in order |
| `re.test(s)` or `re(s)` | A Boolean indicating a full match, without computing captures |

The free functions `rexc::match(re, s)`, `rexc::prefix(re, s)`,
`rexc::search(re, s)`, `rexc::find_all(re, s)` and `rexc::test(re, s)` accept
either kind of expression. A search offset past the end yields no match.

### Captures and lifetimes

- Use `if (auto m = ...)` to check for success. An empty match counts as a
  success. Both `m.view()` and group 0 refer to the entire match. Capture
  groups are numbered from 1 in order of opening parenthesis.
- For static patterns, `m.group<1>()`, `m.group<"year">()`, and structured
  bindings yield `std::string_view` values. A group that did not participate
  yields an empty view. An invalid index or name is a compile-time error.
- `m[i]` and the name lookup `m["name"]` return
  `std::optional<std::string_view>`. An unknown or unmatched group yields
  `std::nullopt`.
- **Matches and ranges borrow the input.** Keep the input buffer alive and
  unchanged while using them. Dynamic matches that need group metadata retain
  the compiled pattern. A dynamic range retains it unless the search
  can reject the input immediately. You can discard the original pattern string
  after compilation.

A successful empty capture and a missing capture are distinct.

```cpp
#include <rexc/rexc.hh>

int main() {
  constexpr auto fields = rexc::regex<"(?<first>a)?(?<second>b*)">;
  constexpr auto m = fields.match("");
  static_assert(m && !m["first"]);
  static_assert(m["second"].has_value() && m["second"]->empty());
  static_assert(fields.capture_count() == 2);
}
```

### Reusing capture storage

Static matches store all offsets or views inline. A dynamic `rexc::Match`
stores up to eight groups plus group zero inline. For larger patterns,
`re->search(text, caps)` reuses a `rexc::Captures` object's storage after
it has grown to fit. A borrowed result and all its copies become invalid
when you reuse or destroy `caps`. Each concurrent search needs its own
scratch object.

```cpp
#include <rexc/rexc.hh>

int main() {
  auto re = rexc::compile("(a)(b)(c)(d)(e)(f)(g)(h)(?<tail>i+)");
  if (!re) return 1;
  rexc::Captures caps;
  for (auto text : {"abcdefghi", "abcdefghii"}) {
    auto m = re->search(text, caps);
    if (!m || !m["tail"]) return 1;
  }
}
```

### Match order

Alternatives take priority from left to right. Repetitions are greedy by
default. Add `?` to prefer fewer repetitions while still satisfying the rest
of the pattern. For example, `<.*?>` finds `<a>` first in `<a><b>`, while
`<.*>` finds the entire input.
For example, with pattern `a|ab` and input `ab`, `prefix` returns `a` and
`match` returns `ab`.

After an empty match, `find_all` advances by one byte. An empty match at the
end of the input ends the iteration. Anchors always refer to the original
input.

## Pattern syntax

Matching operates on bytes. Character shorthands and group names use ASCII.
Use `a|b` for alternation and `ab` for concatenation.

| Syntax | Meaning |
| --- | --- |
| `(?i)` | Ignore ASCII case from this point to the end of the enclosing group or pattern |
| `(?i:...)` | Ignore ASCII case inside this non-capturing group |
| `\b` | Word boundary between a `\w` byte and a non-word byte or input edge. Inside a class it matches backspace. |
| `\xHH` | Byte specified by two hexadecimal digits |
| `[[:alpha:]]` | ASCII classes include `alpha`, `alnum`, `digit`, `lower`, `upper` and `space` |
| `.` | Any byte except LF |
| `^`, `$` | Start and end of the input |
| `[abc]`, `[a-z]`, `[^a-z]` | Character classes, ranges, and negated classes |
| `\d`, `\w`, `\s` | Digit, word character, and whitespace |
| `\D`, `\W`, `\S` | Complements of the corresponding lowercase classes |
| `\n`, `\r`, `\t`, `\0` | LF, CR, tab, and NUL |
| `\.`, `\*` | Examples of escaped punctuation |
| `ab` | Concatenation |
| `(...)`, `(?:...)`, `(?<name>...)` | Capturing, non-capturing, and named groups |
| `*`, `+`, `?`, `{n}`, `{n,}`, `{n,m}` | Greedy repetition |
| `*?`, `+?`, `??`, `{n,}?`, `{n,m}?` | Lazy repetition |

For example, `a(?i:b)c` matches `aBc` and rejects `aBC`. The unscoped
`a(?i)bc` accepts both. A search with a starting offset checks word
boundaries against the original input, so `\bword` cannot match inside
`sword` even if the search starts at offset 1.

Backreferences, lookahead, lookbehind, and Unicode character
properties are unsupported.

### Compilation limits

A pattern can have up to 32 capture groups and 63 levels of nested parentheses.

| Resource | Static | Dynamic |
| --- | ---: | ---: |
| Syntax nodes | 256 | 32,768 |
| Instructions including accept | 256 | 16,384 |
| DFA states | 512 | 2,048 before fallback |
| Lowering steps | 4,095 | 65,535 |

For both APIs, a greedy byte-class star followed by 6–64 mandatory byte
classes without captures uses a fixed-size history plan. This avoids
DFA state expansion for patterns such as `[ab]*a[ab]{16}`.

Dynamic patterns such as `a{256}` use the large-program matcher when they
outgrow the compact instruction graph. Reaching the dynamic DFA state limit
also selects this matcher. Long raw byte literals without regex syntax
bypass both limits and use a linear substring index. For example, a 64 KiB
literal is valid. Repetitions and embedded literals still count toward the
expanded instruction budget.

For dynamic patterns, `error().offset` gives the byte offset of a syntax or
resource-limit error and `error().detail` explains the cause. Static patterns
are also subject to the C++ compiler's constant evaluation limits.

## UTF-8 mode

Include [utf8.hh](../include/rexc/utf8.hh) to opt in. Supply UTF-8 bytes
in ordinary `char` strings. Matches still borrow the subject.

```cpp
#include <cassert>
#include <rexc/utf8.hh>

int main() {
  namespace u = rexc::utf8;
  static_assert(u::regex<".">.test("🦊"));
  auto re = u::compile("(?<kana>[ぁ-ん]+)");
  assert(re && re->search("abcあいう🦊")["kana"] == "あいう");
}
```

- `utf8::regex<P>` and `utf8::Regex` provide `match`, `prefix`, `search`,
  `search_from`, `test`, `operator()`, `capture_count` and `find_all`.
  The returned matches keep the usual group accessors.
- `utf8::compile(pattern, backend)` returns `utf8::Result` with a boolean
  conversion, `*`, `->` and `error()`. Diagnostics refer to the original
  pattern's byte offsets. The default backend is automatic.
- Dot consumes one Unicode scalar except LF. Literals and bracket ranges
  consume whole scalars. An empty match advances by one scalar during
  iteration. A starting byte offset inside a character rounds forward.
  `prefix` validates the returned prefix. `search` and `search_from` validate
  from byte zero through the end of the first match. Malformed bytes in
  an unused suffix do not invalidate these results. `test` and `match`
  require a valid subject throughout. `find_all` validates the entire
  subject once per traversal, yielding no matches on malformed input.
- `\xHH` denotes U+0000 through U+00FF. Word boundaries and shorthand
  classes use ASCII rules. No Unicode properties, normalization, grapheme
  clusters, inline folding, named classes or set escapes inside brackets.
  The expansion is capped at 16 KiB and 256 intervals per class. The
  ordinary compiler's instruction and state limits still apply.

## Experimental execution paths

Include [experimental.hh](../include/rexc/experimental.hh) and use
`rexc::experimental`. Constructors take a pattern unless otherwise noted.
They throw `rexc::Error` for unsupported plans. Use the standard API
when a plan is unavailable. See the [measurements](implementation.md#experiments).

- `LoopDfa::test(text)` performs a full match. Each instance lazily
  expands up to 512 states and can throw on reaching that limit during
  matching. Use one instance per worker.
- `TaggedDfa::match(text)` returns `std::optional<Groups>`. The nine
  optional views hold the whole match and up to eight captures. Only
  deterministic chains of bytes, capture boundaries and greedy byte
  loops with disjoint exits qualify. Requires native JIT support and
  at most 16 distinct table-backed classes. Use one instance per worker.
- `ChunkDfa::test(text)` performs a full match with up to 16 DFA states.
- `Dictionary(std::vector<std::string>)` owns up to 1,000 byte literals
  of at least three bytes each. `find(text)` returns the earliest byte
  offset or `std::string_view::npos`. Both Dictionary and ChunkDfa
  require little-endian AArch64 NEON or SSSE3 enabled at compile time.

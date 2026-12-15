# API reference

Compile with C++20. Pick the narrowest header that provides the APIs you use.

| Header | Entry points |
| --- | --- |
| [`<rexc/rexc.hh>`](../include/rexc/rexc.hh) | Static and dynamic patterns |
| [`<rexc/static.hh>`](../include/rexc/static.hh) | `rexc::regex<P>` without runtime compilation or JIT |
| [`<rexc/dynamic.hh>`](../include/rexc/dynamic.hh) | `rexc::compile(pattern)` without static plans |
| [`<rexc/bytes.hh>`](../include/rexc/bytes.hh) | Both byte APIs without Unicode tables |

**Unicode 16.0 is the default.** Supply UTF-8 in ordinary `char` strings.
The default headers also expose their byte counterparts under `rexc::bytes`.
To migrate from the earlier Unicode headers, drop the `unicode::` qualifier
and include the corresponding default header. For earlier byte semantics,
add `bytes::` to expression and match types and to pattern creation calls.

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
  native code generation when supported. `rexc::Backend::no_jit` skips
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
#include <rexc/dynamic.hh>

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  auto re = rexc::compile(argv[1], rexc::Backend::no_jit);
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
| `re.search(s)` | The leftmost match, with a default byte offset of zero |
| `re.search(s, offset)` | Start searching at a byte offset, keeping anchors relative to the original input |
| `re.capture_count()` | Number of capturing groups, excluding group 0 |
| `re.find_all(s)` | An input range of non-overlapping matches in order |
| `re.find_all(s).count()` | Number of matches in the range as `std::size_t`, including empty matches |
| `re.test(s)` or `re(s)` | A Boolean indicating a full match |
| `re.contains(s)` | A Boolean indicating a match anywhere |

The free functions `rexc::match(re, s)`, `rexc::prefix(re, s)`,
`rexc::search(re, s)`, `rexc::find_all(re, s)` and `rexc::test(re, s)` accept
either kind of expression. Both `re.search(s, offset)` and
`rexc::search(re, s, offset)` default to byte offset zero. An offset past
the end yields no match.

Use `count()` when only the number of matches matters. It starts at the
beginning of the range and leaves existing iterators untouched. The same
operation works in both modes. Each call computes the
count again.

```cpp
#include <rexc/static.hh>

int main() {
  constexpr auto numbers = rexc::regex<R"(\d+)">;
  static_assert(numbers.find_all("x=3 y=12").count() == 2);
  static_assert(rexc::regex<"a*">.find_all("aa!").count() == 3);
}
```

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
#include <rexc/static.hh>

int main() {
  constexpr auto fields = rexc::regex<"(?<first>a)?(?<second>b*)">;
  constexpr auto m = fields.match("");
  static_assert(m && !m["first"]);
  static_assert(m["second"].has_value() && m["second"]->empty());
  static_assert(fields.capture_count() == 2);
}
```

### Reusing capture storage

Static matches store views inline. Dynamic matches store up to eight
groups plus group zero inline. Use `rexc::Captures` with `re.search(s, caps)`
to reuse Unicode matcher scratch space. The match owns its capture storage
and still borrows the input. Each concurrent search needs a separate buffer.

The byte engine has its own `rexc::bytes::Captures`. Byte matches can borrow
capture storage from it. Consume them before reusing or destroying the buffer.

```cpp
#include <rexc/dynamic.hh>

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

### Visiting dynamic matches

Use `re.contains(text)` for a boolean substring search in either mode. It returns the same result as `bool(re.search(text))`.
`re.test(text)` checks the entire input. For example, with pattern `\d+`
and input `abc123`, `contains` returns true and `test` returns false.

Use `find_all` for both whole matches and captures. Read `m.view()` for
the matched text and `m[i]` or `m["name"]` for a group. A reference to
the current match lasts until the iterator advances. Copy the match or
save individual views to keep them longer. The input must still be alive
and unchanged.

```cpp
#include <rexc/dynamic.hh>

int main() {
  auto re = rexc::compile(R"((\w+)=(\d+))");
  if (!re) return 1;
  std::size_t bytes = 0;
  std::string_view last;
  for (const auto& m : re->find_all("x=3 y=12")) {
    bytes += m.view().size();
    last = *m[2];
  }
  return bytes == 7 && last == "12" ? 0 : 1;
}
```

### Match order

Alternatives take priority from left to right. Repetitions are greedy by
default. Add `?` to prefer fewer repetitions while still satisfying the rest
of the pattern. For example, `<.*?>` finds `<a>` first in `<a><b>`, while
`<.*>` finds the entire input.
For example, with pattern `a|ab` and input `ab`, `prefix` returns `a` and
`match` returns `ab`.

After an empty match, `find_all` advances one scalar in Unicode mode or
one byte in byte mode. An empty match at the
end of the input ends the iteration. Anchors always refer to the original
input.

## Pattern syntax

Matching operates on Unicode scalars by default. Group names use ASCII.
Use `a|b` for alternation and `ab` for concatenation.

| Syntax | Meaning |
| --- | --- |
| `(?s)` | Let dot match LF |
| `(?m)` | Also match line boundaries at LF |
| `(?x)` | Ignore whitespace and `#` comments between terms |
| `(?i)` | Ignore case from this point to the end of the enclosing group or pattern |
| `(?i:...)` | Ignore case inside this non-capturing group |
| `\b` | Word boundary between a word character and a non-word character or input edge. Inside a class it matches backspace. |
| `\xHH` | U+0000–U+00FF, or a raw byte in byte mode |
| `[[:alpha:]]` | ASCII classes include `alpha`, `alnum`, `digit`, `lower`, `upper` and `space` |
| `.` | Any scalar or byte except LF |
| `^`, `$` | Start and end of the input |
| `[abc]`, `[a-z]`, `[^a-z]` | Character classes, ranges, and negated classes |
| `\d`, `\w`, `\s` | Digit, word character, and whitespace |
| `\D`, `\W`, `\S` | Complements of the corresponding lowercase classes |
| `\n`, `\r`, `\t`, `\0` | LF, CR, tab, and NUL |
| `\.`, `\*` | Examples of escaped punctuation |
| `ab` | Concatenation |
| `(...)`, `(?:...)`, `(?<name>...)`, `(?P<name>...)` | Capturing, non-capturing, and named groups |
| `*`, `+`, `?`, `{n}`, `{n,}`, `{n,m}` | Greedy repetition |
| `*?`, `+?`, `??`, `{n,}?`, `{n,m}?` | Lazy repetition |

For example, `a(?i:b)c` matches `aBc` and rejects `aBC`. The unscoped
`a(?i)bc` accepts both. A search with a starting offset checks word
boundaries against the original input, so `\bword` cannot match inside
`sword` even if the search starts at offset 1.

Backreferences, lookahead and lookbehind are unsupported. See
[Unicode properties](#unicode-properties) for supported categories and scripts.

### Compilation limits

The following limits apply to byte plans. See [Unicode properties](#unicode-properties)
for scalar storage limits. Both byte compilers allow 63 levels of nested parentheses.

| Resource | Static | Dynamic |
| --- | ---: | ---: |
| Capture groups, excluding group zero | 256 | 256 |
| Syntax nodes | 4,096 | 32,768 |
| Instructions including accept | 2,048 | 16,384 |
| Eager DFA states | 512 before fallback | 2,048 before fallback |
| Lowering steps | 4,095 | 65,535 |

For static programs above 256 instructions or 32 captures, the compiler
bounds the number of simultaneous threads by counting byte instructions
that can match the same byte. The maximum count times `captures + 1`
must fit in 8,448 entries. A pattern can hit this storage limit before
reaching either individual limit.

Multiline anchors, larger programs and DFA budget exhaustion can use the
ordered instruction stream built at compile time. C++ constant evaluation
limits apply separately to pattern construction and to each constexpr
match. For instance, 256 adjacent empty captures followed by `a+` can
exceed Clang's default call depth during a constexpr match even when
the pattern compiles and matches at runtime.

For both APIs, a greedy byte-class star followed by 6–64 mandatory byte
classes without captures uses a fixed-size history plan. This avoids
DFA state expansion for patterns such as `[ab]*a[ab]{16}`.

Dynamic patterns such as `a{256}` use the large-program matcher when they
outgrow the compact instruction graph. Reaching the dynamic DFA state limit
also selects this matcher. Eligible searches can build a separate lazy
cache of up to 8,191 states per direction. Copies of the compiled pattern
share that cache. [Bidirectional search](implementation.md#bidirectional-span-search)
describes allocation and fallback behavior.

Long raw byte literals without regex syntax
bypass both limits and use a linear substring index. For example, a 64 KiB
literal is valid. Repetitions and embedded literals still count toward the
expanded instruction budget. Large alternations of nonempty plain
literals can instead use an ordered trie for patterns up to 8 MiB.
More than 32 groups select the dynamic worklist matcher. Its scratch
space grows with the product of instruction and capture counts.

For dynamic patterns, `error().offset` gives the byte offset of a syntax or
resource-limit error and `error().detail` explains the cause. Static patterns
are also subject to the C++ compiler's constant evaluation limits.

## Byte mode

Use byte mode for arbitrary binary input or to retain the earlier ASCII
shorthand classes, word boundaries and case folding. Dot consumes one byte
except LF. Search offsets may point inside a UTF-8 sequence.

```cpp
#include <cassert>
#include <rexc/bytes.hh>

int main() {
  static_assert(rexc::bytes::regex<".">.find_all("猫").count() == 3);
  auto re = rexc::bytes::compile(R"(\w+)");
  assert(re && !re->contains("猫"));
}
```

The earlier lightweight UTF-8 wrapper is internal. When migrating, use
explicit ASCII ranges such as `[0-9]` if Unicode shorthand classes are too
broad. Validate separately if you need to reject a malformed subject in full.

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

## Unicode properties

### Fixed patterns

```cpp
#include <rexc/static.hh>

int main() {
  constexpr auto word = rexc::regex<R"(\b(?<token>\pL+)\b)">;
  static_assert(word.search("!猫β").group<"token">() == "猫β");
}
```

`rexc::regex<P>` supports `match`, `prefix`, `search`, `contains`,
`find_all`, `capture_count`, `test` and the predicate call operator.
A match supports boolean conversion, `view()`, optional lookup by index
or name, and `group<I>()` or `group<"name">()`. Group zero is the whole
match. Views refer to the original input. An unmatched optional group
returns an empty view from `group` and `std::nullopt` from `operator[]`.

The compiler freezes the ordered instruction graph and property intervals.
Search uses fixed storage with a maximum of 65,536 `size_t` words per
call. Larger scratch requirements produce a compile error. The compiler's
constant evaluation budget can also limit large expressions. The byte-only header omits the Unicode database.
The property matcher skips malformed bytes during scalar search. An
explicit raw byte class can consume them.

### Runtime patterns

Include [dynamic.hh](../include/rexc/dynamic.hh) for dynamic UTF-8 matching
with Unicode 16.0 properties. Matching returns byte spans into the original
input. Keep that input alive while reading a match.

```cpp
#include <cassert>
#include <rexc/dynamic.hh>

int main() {
  auto re = rexc::compile(R"((?<name>\p{Greek}+)\s+(\d+))");
  assert(re);
  auto m = re->search("ID αβ １２");
  assert(m && m["name"] == "αβ" && m[2] == "１２");
}
```

- `compile` returns a `Result` with boolean conversion, `operator*`,
  `operator->` and `error()`. A `Regex` offers `test`, `operator()`, `match`,
  `prefix`, `search`, `contains`, `find_all` and `capture_count`.
- A `Match` offers boolean conversion, `view()` and optional captures
  by number or name. `m.participating_count()` returns the number of matched
  groups including group zero. It counts empty captures, skips groups on
  untaken branches and returns zero on a failed match. For example, matching
  `(a)?(b*)` against empty input gives two participating groups, zero and two.
  Iteration reuses scratch storage.
- Use `\pL`, `\p{Lu}`, `\p{Letter}`, `\p{Cyrillic}` and `\P{Nd}` for categories,
  scripts and their complements. The tables also include `Alphabetic`,
  `Lowercase`, `Uppercase`, `White_Space`, `Math`, `Extended_Pictographic`
  and grapheme break values such as `gcb=Extend`. Class expressions support
  intersection (`&&`) and subtraction (`--`).
- Dot and ranges operate on scalar values. `\w`, `\d`, `\s` and `\b` use
  Unicode membership. `(?i)` uses simple case folding. Normalization,
  multi-scalar case folding and automatic grapheme segmentation are absent.
- Invalid bytes cannot satisfy a scalar class. Search can resume after them.
  Use `(?-u:[\x80-\xFF])` or `(?-u:.)` for one raw byte class or dot.
  With these atoms, offsets and empty-match advancement can fall inside a
  scalar. Otherwise `search` skips continuation bytes at its start.
- The portable scalar matcher may allocate working storage. The generated
  [tables](../include/rexc/detail/unicode_data.hh) have a separate
  [Unicode license](../include/rexc/detail/UNICODE-LICENSE.txt).

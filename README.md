# rexc

A header-only C++20 regex library for UTF-8 text and raw bytes. Compile a fixed pattern
at build time or load one at runtime. Both APIs return views into the input.
Unicode 16.0 is the default. Use [byte mode](docs/api.md#byte-mode) for binary data.
See the [experimental engines](docs/engine/jit.md#experiments) for
specialized full matches and dictionary search.

[Documentation](https://gen740.github.io/rexc/) · [API reference](docs/api.md) ·
[Benchmarks](https://gen740.github.io/rexc/benchmarks/) ·
[Memory use](https://gen740.github.io/rexc/benchmarks/#memory) ·
[Run locally](bench/README.md) ·
[CI](https://github.com/gen740/rexc/actions/workflows/ci.yml)

## Quick start

Add `include/` to your compiler's include path. The library needs no third-party
dependencies. Include `<rexc/static.hh>` for compile-time patterns,
`<rexc/dynamic.hh>` for runtime patterns, or `<rexc/rexc.hh>` for both.
For byte patterns, `<rexc/bytes_static.hh>` and `<rexc/bytes_dynamic.hh>`
keep the unused compiler and Unicode implementation out of the translation unit.
All six headers work [without the C++ standard library](docs/api.md#without-the-c-standard-library).
The example uses `<rexc/tuple.hh>` for structured bindings and `<iostream>` for output.
Save the following program as `example.cc`.

```cpp
#include <iostream>
#include <rexc/rexc.hh>
#include <rexc/tuple.hh>

constexpr auto date =
    rexc::regex<R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))">;

static_assert(date.match("2026-12-14").group<"year">() == "2026");

int main() {
  rexc::View input = "2026-12-14";
  if (auto m = date.match(input)) {
    auto [full, year, month, day] = m;
    std::cout << year << ' ' << month << ' ' << day << '\n';
  }

  auto re = rexc::compile(R"((?<year>\d{4})-\d{2}-\d{2})");
  if (!re) {
    std::cerr << re.error().offset << ": " << re.error().detail << '\n';
    return 1;
  }
  for (auto m : re->find_all("2026-12-14 and 2027-01-01")) {
    std::cout << m.view() << ' ' << m["year"].value() << '\n';
  }
}
```

```sh
c++ -std=c++20 -O2 -Iinclude example.cc -o example
./example
```

For CMake projects, check out rexc in `vendor/rexc` and link the interface target.

```cmake
add_subdirectory(vendor/rexc)
target_link_libraries(app PRIVATE rexc::rexc)
```

## Choose an operation

| Operation | Use it for |
| --- | --- |
| `re.test(s)` or `re(s)` | Check the whole input |
| `re.contains(s)` | Check for a match anywhere |
| `re.match(s)` | Match the whole input and read captures |
| `re.prefix(s)` | Read a token from the start |
| `re.search(s)` | Find the first match anywhere |
| `re.find_all(s)` | Iterate over non-overlapping matches |

Use `m[1]` or `m["year"]` for optional captures with either API.
Static matches also support `m.group<"year">()`. Add `<rexc/tuple.hh>` for structured bindings.
Keep the input alive and unchanged while using matches and ranges.

## Scope and platforms

Dot matches a Unicode scalar except LF. Word boundaries, shorthand classes
and simple case folding use Unicode rules. Offsets still count bytes.
Backreferences and lookaround are unsupported.

```cpp
#include <rexc/rexc.hh>

int main() {
  static_assert(rexc::regex<".">.test("猫"));
  static_assert(!rexc::bytes::regex<".">.test("猫"));
  static_assert(rexc::regex<R"(\w+)">.contains("!猫!"));
}
```

For the previous byte semantics, use `rexc::bytes::regex<P>` and
`rexc::bytes::compile(pattern)`. Include only `<rexc/bytes.hh>` to skip the
Unicode tables. See [syntax and limits](docs/api.md#pattern-syntax).

The optional native JIT targets ARM64 and x86-64 on macOS and Linux.
On eligible byte plans it accelerates full matches, fixed-width candidate checks, deterministic
capture sequences and recurring search loops. Large dynamic expressions
fall back to a bounded worklist. See [Unicode properties](docs/api.md#unicode-properties)
for code point matching and malformed input.
WebAssembly uses the portable engine with optional SIMD128. For a one-off
pattern, use `rexc::compile(pattern, rexc::no_jit)`. For repeated
checks, compile once and reuse the result. Use `re->jit_status()` to see
which backend is available and why native compilation might have fallen back.

- [Engine and memory use](docs/implementation.md)
- [Build, test and benchmark](docs/testing.md)

## License

[MIT](LICENSE) © 2026 gen740.

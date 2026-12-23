#pragma once
#include "../api/bytes_static.hh"
#include "../base/util.hh"
#include "../unicode/utf8_lower.hh"

namespace rexc::utf8::impl {

// Freeze the expansion once. Only runtime errors need source offsets.
struct StaticBytes {
  char bytes[expansion_limit]{};
  size_t size = 0;

  constexpr void append(char c, size_t origin) {
    if (size == sizeof(bytes))
      ::rexc::detail::invalid({origin, "UTF-8 expansion too large"});
    bytes[size++] = c;
  }
};

template <Literal P>
consteval auto lower() {
  constexpr auto result = [] {
    Lower<StaticBytes> b{P.view()};
    b.build();
    return static_cast<StaticBytes&>(b);
  }();
  char text[result.size + 1]{};
  base::copy_n(result.bytes, result.size, text);
  return Literal{text};
}

}  // namespace rexc::utf8::impl

#pragma once
#include "detail/utf8_expression.hh"
#include "static.hh"

namespace rexc::utf8 {
namespace impl {

// Freeze the expansion once. Only runtime errors need source offsets.
struct StaticBytes {
  char bytes[16384]{};
  size_t size = 0;

  constexpr void append(char c, size_t origin) {
    if (size == sizeof(bytes)) throw Error{origin, "UTF-8 expansion too large"};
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
  std::copy_n(result.bytes, result.size, text);
  return Literal{text};
}

}  // namespace impl

template <Literal P>
inline constexpr auto regex = impl::Expression{rexc::regex<impl::lower<P>()>};

}  // namespace rexc::utf8

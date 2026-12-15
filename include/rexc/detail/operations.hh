#pragma once
#include <string_view>

namespace rexc {

template <class R>
constexpr auto match(const R& re, std::string_view text) {
  return re.match(text);
}

template <class R>
constexpr auto search(const R& re, std::string_view text,
                      std::size_t offset = 0) {
  return re.search(text, offset);
}

template <class R>
constexpr auto prefix(const R& re, std::string_view text) {
  return re.prefix(text);
}

template <class R>
constexpr auto find_all(const R& re, std::string_view text) {
  return re.find_all(text);
}

template <class R>
constexpr bool test(const R& re, std::string_view text) {
  return re.test(text);
}

}  // namespace rexc

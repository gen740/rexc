#pragma once
#include <string_view>

namespace rebar {
template <class F>
void lines(std::string_view text, F visit) {
  while (!text.empty()) {
    auto pos = text.find('\n');
    auto line = text.substr(0, pos);
    if (pos != text.npos && line.ends_with('\r')) line.remove_suffix(1);
    visit(line);
    if (pos == text.npos) break;
    text.remove_prefix(pos + 1);
  }
}

template <class R>
std::size_t matching_lines(R& re, std::string_view text) {
  std::size_t total = 0;
  lines(text, [&](auto line) { total += re.contains(line); });
  return total;
}
}  // namespace rebar

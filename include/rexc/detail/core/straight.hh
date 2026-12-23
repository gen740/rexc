#pragma once
#include "instruction.hh"

namespace rexc::detail {

// A single path has fixed width. Materialize capture boundaries only after
// verifying a window. Boolean calls need just the whole-match slot.
template <size_t Slots, class View>
constexpr void verify_straight(const auto& p, View text, Mode mode, size_t start,
                               auto* out, auto next, auto fail) {
  if (text.size() < p.length || (mode == Mode::full && text.size() != p.length))
    return;
  auto last = mode == Mode::search ? text.size() - p.length : 0;
  for (size_t i = start; i <= last; ++i) {
    if (mode == Mode::search) {
      i = next(i, last);
      if (i == View::npos) return;
    }
    size_t pos = i;
    int pc = p.entry;
    while (pc) {
      auto n = p.code[pc];
      if (n.op == Op::byte &&
          !p.sets[n.a].has(static_cast<unsigned char>(text[pos++])))
        break;
      if ((n.op == Op::begin && pos != 0) ||
          (n.op == Op::end && pos != text.size()))
        break;
      pc = n.b;
    }
    if (pc) continue;
    out[0] = text.substr(i, p.length);
    if constexpr (Slots > 1) {
      if (p.names.size() <= 1) return;
      size_t opens[Slots]{};
      pos = i;
      for (int j = p.entry; j; j = p.code[j].b) {
        auto n = p.code[j];
        if (n.op == Op::byte) ++pos;
        if (n.op == Op::save) {
          if (!valid_tag(n.a, p.names.size()) || size_t(n.a) / 2 >= Slots)
            return fail("invalid straight tag");
          auto id = n.a / 2;
          if (n.a % 2 == 0)
            opens[id] = pos;
          else
            out[id] = text.substr(opens[id], pos - opens[id]);
        }
      }
    }
    return;
  }
}

}  // namespace rexc::detail

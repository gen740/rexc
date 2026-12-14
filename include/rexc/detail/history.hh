#pragma once
#include "program.hh"

namespace rexc::detail {

// C* followed by a fixed sequence of byte classes. A DFA might need one
// state per possible suffix history. Shift-And stores all active suffix
// lengths in a word and never materializes their cross product.
struct History {
  static constexpr bool supports(const auto& p) {
    if (p.names.size() != 1 || p.straight) return false;
    auto loop = p.code[p.entry];
    if (loop.op != Op::alt) return false;
    auto body = p.code[loop.a];
    if (body.op != Op::byte || body.b != p.entry) return false;
    unsigned n = 0;
    for (int pc = loop.b; pc; pc = p.code[pc].b) {
      if (p.code[pc].op != Op::byte || ++n > 64) return false;
    }
    // Short tails already fit comfortably in the ordinary DFA.
    return n >= 6;
  }

  std::uint64_t masks[256]{};
  bool body[256]{};
  size_t width = 0;

  constexpr explicit History(const auto& p) {
    auto loop = p.code[p.entry];
    for (int c = 0; c < 256; ++c) body[c] = p.sets[p.code[loop.a].a].has(c);
    for (int pc = loop.b; pc; pc = p.code[pc].b, ++width) {
      auto set = p.sets[p.code[pc].a];
      for (int c = 0; c < 256; ++c)
        if (set.has(c)) masks[c] |= std::uint64_t(1) << width;
    }
  }

  constexpr bool full(View s) const {
    if (s.size() < width) return false;
    auto split = s.size() - width;
    for (size_t i = 0; i < width; ++i)
      if (!(masks[static_cast<unsigned char>(s[split + i])] &
            (std::uint64_t(1) << i)))
        return false;
    for (size_t i = 0; i < split; ++i)
      if (!body[static_cast<unsigned char>(s[i])]) return false;
    return true;
  }

  constexpr View scan(View s, size_t start, bool search) const {
    if (start >= s.size() || s.size() - start < width) return {};
    std::uint64_t live = 0;
    auto done = std::uint64_t(1) << (width - 1);
    size_t end = View::npos;
    for (size_t i = start; i < s.size(); ++i) {
      live = ((live << 1) | 1) & masks[static_cast<unsigned char>(s[i])];
      if (i - start + 1 < width) continue;
      if (live & done) end = i + 1;
      // The earliest possible start for this suffix is the beginning
      // of the C run immediately preceding it. Its last hit is greedy.
      auto first = i + 1 - width;
      if (!body[static_cast<unsigned char>(s[first])]) {
        if (end != View::npos || !search) break;
        start = first + 1;
      }
    }
    return end == View::npos ? View{} : s.substr(start, end - start);
  }
};

}  // namespace rexc::detail

#pragma once
#include "../scan/scan.hh"

namespace rexc::detail {

// C* followed by a fixed sequence of byte classes. A DFA might need one
// state per possible suffix history. Shift-And stores all active suffix
// lengths in a word and never materializes their cross product.
struct History {
  // A terminal choice of two single bytes has no continuation or tags.
  // Either branch consumes one byte and accepts at exactly the same end.
  static constexpr bool terminal_pair(const auto& p, Node node) {
    if (node.op != Op::alt) return false;
    auto a = p.code[node.a], b = p.code[node.b];
    return a.op == Op::byte && !a.b && b.op == Op::byte && !b.b;
  }

  static constexpr bool supports(const auto& p) {
    if (p.names.size() != 1 || p.straight) return false;
    auto loop = p.code[p.entry];
    if (loop.op != Op::alt) return false;
    auto body = p.code[loop.a];
    if (body.op != Op::byte || body.b != p.entry) return false;
    unsigned n = 0;
    for (int pc = loop.b; pc; pc = p.code[pc].b) {
      if (++n > 64) return false;
      if (terminal_pair(p, p.code[pc])) break;
      if (p.code[pc].op != Op::byte) return false;
    }
    // Short tails already fit comfortably in the ordinary DFA.
    return n >= 6;
  }

  std::uint64_t masks[256]{};
  bool body[256]{};
  size_t width = 0;
  Interval range;
  int excluded = -1;
  bool delimited = true;

  constexpr explicit History(const auto& p)
      : range(p.sets[p.code[p.code[p.entry].a].a]) {
    auto loop = p.code[p.entry];
    auto members = p.sets[p.code[loop.a].a];
    for (int c = 0; c < 256; ++c) {
      body[c] = members.has(c);
      if (!body[c]) excluded = excluded == -1 ? c : -2;
    }
    for (int pc = loop.b; pc; pc = p.code[pc].b, ++width) {
      auto n = p.code[pc];
      bool pair = terminal_pair(p, n);
      auto set = p.sets[pair ? p.code[n.a].a : n.a];
      if (pair) {
        auto other = p.sets[p.code[n.b].a];
        for (int i = 0; i < 4; ++i) set.words[i] |= other.words[i];
      }
      for (int c = 0; c < 256; ++c)
        if (set.has(c)) {
          masks[c] |= std::uint64_t(1) << width;
          if (body[c] != (!pair && n.b != 0)) delimited = false;
        }
      if (pair) {
        ++width;
        break;
      }
    }
  }

  constexpr size_t body_end(View s) const {
    if (!std::is_constant_evaluated() && s.size() >= 16) {
      if (excluded >= 0) return s.find(char(excluded));
      if (range.hi >= 0) return next_in<true>(s, 0, range);
    }
    for (size_t i = 0; i < s.size(); ++i)
      if (!body[static_cast<unsigned char>(s[i])]) return i;
    return View::npos;
  }

  constexpr bool suffix(View s) const {
    auto split = s.size() - width;
    for (size_t i = 0; i < width; ++i)
      if (!(masks[static_cast<unsigned char>(s[split + i])] &
            (std::uint64_t(1) << i)))
        return false;
    return true;
  }

  constexpr bool full(View s) const {
    return s.size() >= width && suffix(s) &&
           body_end(s.substr(0, s.size() - width)) == View::npos;
  }

  constexpr View scan(View s, size_t start, bool search) const {
    if (start >= s.size() || s.size() - start < width) return {};
    // When only the final class lies outside the loop, each run has
    // exactly one possible end. A failed window rules out every later
    // start in the same run. The next run starts beyond the separator.
    if (delimited) {
      while (s.size() - start >= width) {
        auto end = body_end(s.substr(start));
        if (end == View::npos) break;
        auto run = s.substr(start, end + 1);
        if (run.size() >= width && suffix(run)) return run;
        if (!search) break;
        start += run.size();
      }
      return {};
    }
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

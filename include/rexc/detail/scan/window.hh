#pragma once
#include "../base/util.hh"
#include "../engine/run.hh"

namespace rexc::detail {

// Acyclic alternatives can share a fixed window when every branch consumes
// the same width and sets exactly the same tags at exactly the same offsets.
// The DFA verifies correlations between alternatives after filtering.
struct Window {
  Filter filter;
  unsigned char tags[inline_tags]{};
  unsigned char length = 0;
  bool anchored = false;

  constexpr Window() = default;

  constexpr explicit Window(const auto& p, bool fixed = false) {
    if (p.code.size() > limit || (p.straight && !fixed) ||
        p.names.size() > base::size(tags) / 2 || p.names.size() <= 1)
      return;
    auto entry = p.entry;
    if (p.code[entry].op == Op::begin) {
      anchored = true;
      entry = p.code[entry].b;
    }
    int widths[limit]{};
    unsigned saved[limit]{};
    // Lowering emits continuations before their predecessors. A forward
    // edge indicates a loop, for which these offsets need not be fixed.
    for (int i = 1; i <= entry; ++i) {
      auto n = p.code[i];
      if (n.b >= i) return;
      widths[i] = widths[n.b];
      saved[i] = saved[n.b];
      if (n.op == Op::byte)
        ++widths[i];
      else if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size())) return;
        auto bit = 1u << n.a;
        if (saved[i] & bit) return;
        saved[i] |= bit;
        tags[n.a] = static_cast<unsigned char>(widths[i]);
      } else if (n.op != Op::alt || n.a >= i || widths[n.a] != widths[i] ||
                 saved[n.a] != saved[i])
        return;
    }
    if (!widths[entry] || saved[entry] + 4 != (1u << (2 * p.names.size())))
      return;
    // Duplicate save instructions can arise from expanded repetitions.
    // Require each tag to have one unique location in the graph.
    unsigned seen = 0;
    base::Array<int, limit> common{};
    for (int i = 1; i <= entry; ++i) {
      auto n = p.code[i];
      if (n.op == Op::save) {
        if (seen & (1u << n.a)) return;
        seen |= 1u << n.a;
      } else if (n.op == Op::byte) {
        if (widths[i] > widths[entry]) return;
        auto& v = common[widths[entry] - widths[i]];
        if (!v)
          v = n.a + 1;
        else if (v != n.a + 1)
          v = -1;
      }
    }
    for (int i = 0; i < widths[entry]; ++i)
      if (common[i] > 0) {
        Interval r(p.sets[common[i] - 1]);
        if (r.lo == r.hi) filter.add(r.lo, i);
      }
    if (anchored || filter.byte >= 0) length = widths[entry];
  }

  constexpr void match(const auto& p, View s, Mode mode, size_t start,
                       Capture* out,
                       bool (*verify)(const char*, size_t) = nullptr) const {
    if (s.size() < length || (mode == Mode::full && s.size() != length)) return;
    const bool scan = mode == Mode::search && !anchored;
    size_t last = scan ? s.size() - length : 0;
    for (; start <= last; ++start) {
      if (scan) {
        start = filter.next(s, start, last);
        if (start == View::npos) break;
      } else if (filter.byte >= 0 &&
                 s[start + filter.offset] != char(filter.byte))
        return;
      auto window = s.substr(start, length);
      if (!(verify ? verify(window.data(), window.size()) : test(p, window)))
        continue;
      out[0] = window;
      for (size_t i = 1; i < p.names.size(); ++i)
        out[i] =
            window.substr(length - tags[2 * i], tags[2 * i] - tags[2 * i + 1]);
      return;
    }
  }
};

}  // namespace rexc::detail

#pragma once
#include "detail/scalar_graph.hh"

namespace rexc::unicode {

template <Literal P>
class StaticRegex {
  using View = detail::View;
  using Mode = detail::Mode;
  static constexpr auto& g = impl::graph<P>;
  static constexpr size_t stride = 2 * g.names.size();
  static constexpr size_t slots =
      3 * g.code.size() + 2 * g.lanes * (stride + 1) + stride;
  static_assert(slots <= 65536, "static Unicode scratch exceeds 65536 words");

 public:
  using Match = detail::StaticMatch<P, impl::graph<P>, StaticRegex<P>>;

 private:
  static constexpr auto required = [] {
    detail::Required plan;
    if constexpr (!g.mixed && g.code.size() <= detail::limit &&
                  (g.names.size() > 1 ||
                   g.code[g.entry].op == detail::Op::begin)) {
      plan.build(
          g,
          [](int i) {
            auto a = g.offsets[i], b = g.offsets[i + 1];
            return a == b ? impl::Interval{-1, -1}
                          : impl::Interval{g.ranges[a].lo, g.ranges[b - 1].hi};
          },
          [](int i) { return g.ascii[i]; });
    }
    return plan;
  }();
  static constexpr detail::UniformRepeat repeat{g};

  static constexpr detail::Capture repeated(View s, size_t pos, Mode mode) {
    if (repeat.begin && pos) return {};
    const bool single = repeat.begin || mode != Mode::search;
    size_t first = pos, count = 0;
    while (pos < s.size() && s.size() - pos >= repeat.width - count) {
      auto before = pos;
      int c = utf8::impl::scalar(s, pos);
      if (!impl::ScalarCursor<P>{pos, c}.accepts(repeat.id)) {
        if (single) return {};
        if (c < 0) pos = before + 1;
        first = pos;
        count = 0;
        continue;
      }
      ++count;
      if constexpr (repeat.width >= 8) {
        size_t step = pos - before, copies = 1;
        while (step <= s.size() - pos && copies <= repeat.width - count &&
               s.substr(before, step) == s.substr(pos, step)) {
          pos += step;
          count += copies;
          if (step < 32) {
            step *= 2;
            copies *= 2;
          }
        }
      }
      if (count == repeat.width) {
        if ((repeat.end || mode == Mode::full) && pos != s.size()) return {};
        return s.substr(first, pos - first);
      }
    }
    return {};
  }

  static constexpr bool fixed = [] {
    if (g.mixed || g.names.size() != 1 || !g.minimum || g.minimum > 128)
      return false;
    for (int pc = g.entry; pc; pc = g.code[pc].b)
      if (g.code[pc].op != detail::Op::byte) return false;
    return true;
  }();
  static constexpr detail::Keywords::Frozen keywords{
      g, [](int id) {
        if (g.mixed || g.offsets[id] == g.offsets[id + 1] ||
            g.ranges[g.offsets[id + 1] - 1].hi >= 128)
          return detail::Bits{};
        return g.ascii[id];
      }};

  static constexpr Match run(View s, Mode mode, size_t pos) {
    Match m;
    if (pos > s.size() || s.size() - pos < g.minimum) return m;
    if constexpr (!g.mixed && repeat.id >= 0 && repeat.width >= 2) {
      m.values[0] = repeated(s, pos, mode);
      return m;
    }
    if (mode == Mode::search) {
      if constexpr (required.byte >= 0)
        if (!std::is_constant_evaluated() && !required.possible(s, pos))
          return m;
      if constexpr (keywords.count) {
        size_t group = 0;
        m.values[0] = keywords.search(s, pos, group, [&](size_t i) {
          impl::ScalarCursor<P> cursor;
          cursor.read(s, i);
          return cursor.boundary(s, i);
        });
        if (group < m.values.size()) m.values[group] = m.values[0];
        return m;
      } else if constexpr (fixed) {
        m.values[0] = impl::scalar_bits<P>.search(s, pos);
        return m;
      }
    }
    std::array<size_t, slots> scratch;
    detail::ThreadMachine::threads(g, s, mode, pos, m.values.data(), scratch,
                                   impl::ScalarCursor<P>{});
    return m;
  }
  friend struct detail::Range<StaticRegex>;

  constexpr void advance(View s, size_t pos, Match& m,
                         detail::RangeCursor<StaticRegex>&) const {
    m = search(s, pos);
  }

 public:
  constexpr Match match(View s) const { return run(s, Mode::full, 0); }

  constexpr Match prefix(View s) const { return run(s, Mode::prefix, 0); }

  constexpr Match search(View s, size_t i = 0) const {
    return run(s, Mode::search, g.mixed ? i : utf8::impl::boundary(s, i));
  }

  constexpr bool contains(View s) const { return bool(search(s)); }

  constexpr bool test(View s) const { return bool(match(s)); }

  constexpr bool operator()(View s) const { return test(s); }

  static constexpr size_t capture_count() { return g.names.size() - 1; }

  constexpr detail::Range<StaticRegex> find_all(View s) const {
    return {*this, s};
  }
};

template <Literal P>
inline constexpr auto regex = [] {
  constexpr auto path = utf8::impl::range_path(P.view());
  if constexpr (path == utf8::impl::RangePath::lower)
    return bytes::regex<utf8::impl::lower<P>()>;
  else if constexpr (path == utf8::impl::RangePath::ascii ||
                     (P.view().size() <= 512 &&
                      utf8::impl::literal_union(P.view())))
    return rexc::bytes::regex<P>;
  else
    return StaticRegex<P>{};
}();

}  // namespace rexc::unicode

namespace rexc {

using unicode::regex;
template <Literal P>
using StaticRegex = std::remove_cv_t<decltype(regex<P>)>;
template <Literal P>
using StaticMatch = decltype(regex<P>.match({}));

}  // namespace rexc

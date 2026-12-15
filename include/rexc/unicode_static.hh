#pragma once
#include "detail/keywords.hh"
#include "detail/threads.hh"
#include "detail/unicode_set.hh"
#include "static.hh"

namespace rexc::unicode {
namespace impl {

// Transient compiler vectors are discarded before the expression escapes
// constant evaluation. Keep only the used graph and flattened intervals.
struct ScalarShape {
  size_t code, names, sets, intervals;
};

template <Literal P>
constexpr auto compile_scalars() {
  Alphabet a;
  Compiler c{P.view(), true};
  c.parse(&a);
  return std::pair{std::move(c.p), std::move(a)};
}

template <Literal P>
consteval ScalarShape scalar_shape() {
  auto [p, a] = compile_scalars<P>();
  size_t total = 0;
  for (auto& s : a.sets) total += s.spans.size();
  return {p.code.size(), p.names.size(), a.sets.size(), total};
}

template <ScalarShape S>
struct ScalarGraph {
  std::array<detail::Node, S.code> code;
  std::array<detail::Name, S.names> names;
  std::array<Interval, S.intervals> ranges;
  std::array<size_t, S.sets + 1> offsets{};
  bool mixed;
  std::array<bool, S.sets> raw{};
  std::array<detail::Bits, S.sets> ascii{};
  int entry;
  size_t minimum;
  size_t lanes = 1;

  constexpr ScalarGraph(const detail::Program& p, const Alphabet& a)
      : mixed(a.mixed), entry(p.entry), minimum(p.min_bytes) {
    // At one scalar position every consuming instruction can enqueue
    // at most once. Distinct ASCII literals cannot enqueue together.
    // Mixed-width threads may be waiting on previous input positions.
    if (mixed)
      lanes = S.code;
    else {
      size_t frequency[128]{}, other = 0;
      for (auto n : p.code)
        if (n.op == detail::Op::byte) {
          auto& r = a.sets[n.a].spans;
          if (r.size() == 1 && r[0].lo == r[0].hi && r[0].hi < 128)
            ++frequency[r[0].lo];
          else
            ++other;
        }
      lanes = std::max(
          size_t{1},
          other + *std::max_element(std::begin(frequency), std::end(frequency)));
    }
    std::copy(p.code.begin(), p.code.end(), code.begin());
    for (size_t i = 0; i < S.names; ++i) names[i] = p.names[i];
    for (size_t i = 0; i < S.sets; ++i) {
      raw[i] = a.sets[i].raw;
      ascii[i] = a.sets[i].ascii;
      auto& r = a.sets[i].spans;
      std::copy(r.begin(), r.end(), ranges.begin() + offsets[i]);
      offsets[i + 1] = offsets[i] + r.size();
    }
  }
};

template <Literal P>
inline constexpr auto graph = []() consteval {
  auto [p, a] = compile_scalars<P>();
  return ScalarGraph<scalar_shape<P>()>{p, a};
}();

inline constexpr auto word_ranges = []() consteval {
  constexpr auto prop = lookup_property("word", 0);
  std::array<Interval, prop->count> out;
  auto values = decode_property(prop);
  std::copy(values.begin(), values.end(), out.begin());
  return out;
}();

template <Literal P>
struct ScalarCursor {
  size_t next = 0;
  int value = -1;
  unsigned char byte = 0;
  size_t remaining = 0;

  constexpr void read(View s, size_t pos) {
    next = pos;
    value = pos == s.size() ? -1 : utf8::impl::scalar(s, next);
    if (value < 0) next = pos + 1;
    if constexpr (graph<P>.mixed) {
      if (pos < s.size()) byte = static_cast<unsigned char>(s[pos]);
      remaining = next - pos - 1;
      next = pos + 1;
    }
  }

  constexpr size_t delay(int id) const
    requires(graph<P>.mixed)
  {
    return graph<P>.raw[id] ? 0 : remaining;
  }

  constexpr bool accepts(int id) const {
    auto& g = graph<P>;
    if constexpr (g.mixed)
      if (g.raw[id]) return g.ascii[id].has(byte);
    if (value >= 0 && value < 128) return g.ascii[id].has(value);
    auto lo = g.offsets[id];
    return value >= 0 &&
           contains(Spans(g.ranges).subspan(lo, g.offsets[id + 1] - lo), value);
  }

  constexpr bool boundary(View s, size_t pos) const {
    int left = -1;
    if (pos) {
      size_t start = pos - 1;
      while (start && pos - start < 4 && (s[start] & 192) == 128) --start;
      left = utf8::impl::scalar(s.substr(0, pos), start);
      if (start != pos) left = -1;
    }
    return contains(word_ranges, left) != contains(word_ranges, value);
  }
};

// Valid UTF-8 literals are self-synchronizing. A union of nonempty
// literal strings has exactly the same byte spans in both alphabets.
constexpr bool literal_union(View s) {
  if (s.empty() || s.size() > 512 || !utf8::impl::valid(s)) return false;
  for (;;) {
    bool wrapped = s.starts_with("(?:");
    if (wrapped) s.remove_prefix(3);
    auto i = s.find_first_of(R"(\^$.*+?[]{}()|)");
    if (i == 0) return false;
    if (i == View::npos) return !wrapped;
    s.remove_prefix(i);
    if (wrapped) {
      if (!s.starts_with(")")) return false;
      s.remove_prefix(1);
      if (s.empty()) return true;
    }
    if (!s.starts_with("|") || s.size() == 1) return false;
    s.remove_prefix(1);
  }
}

// Shift-And over scalars. Only ASCII lanes need a precomputed mask.
// Non-ASCII inputs consult predicates at active positions.
template <Literal P>
struct ScalarBits {
  static constexpr auto& g = graph<P>;
  static constexpr size_t width = g.minimum;
  using Mask = std::array<std::uint64_t, (width + 63) / 64>;
  std::array<Mask, 128> masks{};
  std::array<int, width> ids{};

  constexpr ScalarBits() {
    int pc = g.entry;
    for (size_t i = 0; i < width; ++i) {
      auto n = g.code[pc];
      ids[i] = n.a;
      auto b = g.ascii[n.a];
      for (int j = 0; j < 2; ++j)
        for (auto x = b.words[j]; x; x &= x - 1)
          masks[j * 64 + std::countr_zero(x)][i / 64] |= std::uint64_t{1}
                                                         << (i % 64);
      pc = n.b;
    }
  }

  constexpr detail::Capture search(View s, size_t pos) const {
    Mask state{};
    while (pos < s.size()) {
      auto first = pos;
      int c = static_cast<unsigned char>(s[pos]);
      if (c < 128)
        ++pos;
      else
        c = utf8::impl::scalar(s, pos);
      if (c < 0) {
        pos = first + 1;
        state = {};
        continue;
      }
      std::uint64_t carry = 1;
      for (size_t i = 0; i < state.size(); ++i) {
        auto next = (state[i] << 1) | carry;
        carry = state[i] >> 63;
        if (c < 128)
          state[i] = next & masks[c][i];
        else {
          state[i] = 0;
          for (auto x = next; x; x &= x - 1) {
            auto k = i * 64 + std::countr_zero(x);
            if (k < width && ScalarCursor<P>{pos, c}.accepts(ids[k]))
              state[i] |= x & -x;
          }
        }
      }
      if (state.back() & (std::uint64_t{1} << ((width - 1) % 64))) {
        auto begin = pos;
        for (size_t j = 0; j < width; ++j) {
          do {
            --begin;
          } while ((s[begin] & 192) == 128);
        }
        return s.substr(begin, pos - begin);
      }
    }
    return {};
  }
};

template <Literal P>
inline constexpr ScalarBits<P> scalar_bits{};

}  // namespace impl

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
  struct Match {
    std::array<detail::Capture, g.names.size()> values{};

    constexpr explicit operator bool() const { return bool(values[0]); }

    constexpr View view() const { return values[0].value_or(View{}); }

    constexpr detail::Capture operator[](size_t i) const {
      return i < values.size() ? values[i] : detail::Capture{};
    }

    constexpr detail::Capture operator[](View name) const {
      return (*this)[detail::lookup(P.view(), g.names, name)];
    }

    template <size_t I>
    constexpr View group() const {
      static_assert(I < g.names.size());
      return values[I].value_or(View{});
    }

    template <Literal Name>
    constexpr View group() const {
      return group<detail::lookup(P.view(), g.names, Name.view())>();
    }
  };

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
    m = search_from(s, pos);
  }

 public:
  constexpr Match match(View s) const { return run(s, Mode::full, 0); }

  constexpr Match prefix(View s) const { return run(s, Mode::prefix, 0); }

  constexpr Match search_from(View s, size_t i) const {
    return run(s, Mode::search, g.mixed ? i : utf8::impl::boundary(s, i));
  }

  constexpr Match search(View s) const { return search_from(s, 0); }

  constexpr bool test(View s) const { return bool(match(s)); }

  constexpr bool operator()(View s) const { return test(s); }

  static constexpr size_t capture_count() { return g.names.size() - 1; }

  constexpr detail::Range<StaticRegex> find_all(View s) const {
    return {*this, s};
  }
};

template <Literal P>
inline constexpr auto regex = [] {
  if constexpr (impl::literal_union(P.view()))
    return rexc::regex<P>;
  else
    return StaticRegex<P>{};
}();

}  // namespace rexc::unicode

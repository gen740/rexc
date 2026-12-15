#pragma once
#include "../scan/keywords.hh"
#include "../compiler/lower_static.hh"
#include "../engine/threads.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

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

}  // namespace rexc::unicode::impl

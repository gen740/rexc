#pragma once
#include "../base/util.hh"
#include "../compiler/lower_static.hh"
#include "../engine/threads.hh"
#include "../scan/keywords.hh"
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
  return base::Pair{base::move(c.p), base::move(a)};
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
  base::Array<detail::Node, S.code> code;
  base::Array<detail::Name, S.names> names;
  base::Array<Interval, S.intervals> ranges;
  base::Array<size_t, S.sets + 1> offsets{};
  bool mixed;
  base::Array<bool, S.sets> raw{};
  base::Array<detail::Bits, S.sets> ascii{};
  int entry;
  size_t minimum;
  size_t lanes = 1;

  constexpr Spans intervals(int id) const {
    return Spans(ranges).subspan(offsets[id], offsets[id + 1] - offsets[id]);
  }

  constexpr bool accepts(int set, int cp) const {
    return cp >= 0 &&
           (cp < 128 ? ascii[set].has(cp) : contains(intervals(set), cp));
  }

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
      lanes =
          base::max(size_t{1}, other + *base::max_element(base::begin(frequency),
                                                          base::end(frequency)));
    }
    base::copy(p.code.begin(), p.code.end(), code.begin());
    for (size_t i = 0; i < S.names; ++i) names[i] = p.names[i];
    for (size_t i = 0; i < S.sets; ++i) {
      raw[i] = a.sets[i].raw;
      ascii[i] = a.sets[i].ascii;
      auto& r = a.sets[i].spans;
      base::copy(r.begin(), r.end(), ranges.begin() + offsets[i]);
      offsets[i + 1] = offsets[i] + r.size();
    }
  }
};

template <Literal P>
inline constexpr auto graph = []() consteval {
  auto [p, a] = compile_scalars<P>();
  return ScalarGraph<scalar_shape<P>()>{p, a};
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
    return g.accepts(id, value);
  }

  constexpr bool boundary(View s, size_t pos) const {
    int left = utf8::impl::previous(s, pos).value;
    return contains(word_ranges, left) != contains(word_ranges, value);
  }
};

// Shift-And over scalars. Only ASCII lanes need a precomputed mask.
// Non-ASCII inputs consult predicates at active positions.
template <Literal P>
struct ScalarBits {
  static constexpr auto& g = graph<P>;
  static constexpr size_t width = g.minimum;
  using Mask = base::Array<uint64_t, (width + 63) / 64>;
  base::Array<Mask, 128> masks{};
  base::Array<int, width> ids{};

  constexpr ScalarBits() {
    int pc = g.entry;
    for (size_t i = 0; i < width; ++i) {
      auto n = g.code[pc];
      ids[i] = n.a;
      auto b = g.ascii[n.a];
      for (int j = 0; j < 2; ++j)
        for (auto x = b.words[j]; x; x &= x - 1)
          masks[j * 64 + base::countr_zero(x)][i / 64] |= uint64_t{1}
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
      uint64_t carry = 1;
      for (size_t i = 0; i < state.size(); ++i) {
        auto next = (state[i] << 1) | carry;
        carry = state[i] >> 63;
        if (c < 128)
          state[i] = next & masks[c][i];
        else {
          state[i] = 0;
          for (auto x = next; x; x &= x - 1) {
            auto k = i * 64 + base::countr_zero(x);
            if (k < width && ScalarCursor<P>{pos, c}.accepts(ids[k]))
              state[i] |= x & -x;
          }
        }
      }
      if (state.back() & (uint64_t{1} << ((width - 1) % 64))) {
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

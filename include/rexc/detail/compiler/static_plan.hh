#pragma once
#include "compiler.hh"
#include "../engine/run.hh"
#include "../scan/suffix.hh"

namespace rexc::detail {

struct Shape {
  size_t names, sets, code, rows, edges;
};

template <Shape S>
struct Frozen {
  std::array<Name, S.names> names{};
  std::array<Bits, S.sets> sets{};
  std::array<Node, S.code> code{};
  std::array<Row, S.rows> rows{};
  std::array<std::uint16_t, S.edges> edges{};
  std::array<unsigned char, 256> classes;
  int entry, width;
  bool straight;
  size_t length, min_bytes;
  int run_set;
  size_t minimum;
  size_t bank_size = 0, empty_after = 0;

  constexpr void copy_program(const auto& p, Shape used) {
    classes = p.classes;
    entry = p.entry;
    width = p.width;
    straight = p.straight;
    length = p.length;
    min_bytes = p.min_bytes;
    run_set = p.run_set;
    minimum = p.minimum;
    for (size_t i = 0; i < used.names; ++i) names[i] = p.names[i];
    std::copy_n(p.sets.begin(), used.sets, sets.begin());
    std::copy_n(p.code.begin(), used.code, code.begin());
    std::copy_n(p.rows.begin(), used.rows, rows.begin());
  }

  constexpr Frozen() = default;

  constexpr Frozen(const auto& p, Shape used) {
    copy_program(p, used);
    bank_size = p.bank_size;
    empty_after = p.empty_after;
    std::copy_n(p.edges.begin(), used.edges, edges.begin());
  }
};

// A constexpr vector cannot outlive its evaluation. Save the result once
// in bounded storage, then copy only the used entries into the final plan.
// Each set needs a syntax node and each DFA row has at most 256 columns.
struct Staged {
  static constexpr Shape capacity{Names::capacity, Compiler::static_limit,
                                  Compiler::static_limit, Compiler::state_limit,
                                  Compiler::state_limit * 256};
  Shape size;
  Frozen<capacity> data;

  constexpr explicit Staged(Compiler c) : size{}, data{} {
    // Write transitions directly into the staging array. The other
    // tables are small and are still needed by the compiler itself.
    c.wide_static = true;
    c.parse();
    data.empty_after = c.empty_after;
    c.check(c.p.sets.size() <= capacity.sets, "too many static character sets");
    // Only consuming instructions enqueue threads. Each can enqueue at
    // most once, and all of them see the same byte at a given position.
    if (c.p.code.size() > limit || c.p.names.size() > Names::compact) {
      data.bank_size = std::max(size_t{1}, c.p.length);
      if (data.bank_size * c.p.names.size() > limit * Names::compact) {
        unsigned frequency[Compiler::static_limit]{}, lanes[256]{};
        for (auto n : c.p.code)
          if (n.op == Op::byte) ++frequency[n.a];
        for (size_t i = 0; i < c.p.sets.size(); ++i)
          Compiler::for_each(c.p.sets[i],
                             [&](int byte) { lanes[byte] += frequency[i]; });
        data.bank_size = std::max(1u, *std::max_element(lanes, lanes + 256));
        c.check(data.bank_size * c.p.names.size() <= limit * Names::compact,
                "static capture scratch limit exceeded");
      }
    } else
      data.bank_size = c.p.code.size();
    // Short fixed-width programs have a complete direct verifier.
    // No operation on these expressions needs the transition table.
    const bool direct = c.p.straight && c.p.length && c.p.length <= 32;
    if (!direct && c.p.names.size() <= Names::compact && !c.line_anchors &&
        c.p.code.size() <= limit && !History::supports(c.p))
      c.determinize([&](int state) {
        c.check(size.edges < data.edges.size(), "DFA edge limit exceeded");
        data.edges[size.edges++] = state;
      });
    if (c.p.rows.empty()) size.edges = 0;
    size.names = c.p.names.size();
    size.sets = c.p.sets.size();
    size.code = c.p.code.size();
    size.rows = c.p.rows.size();
    data.copy_program(c.p, size);
  }
};

template <auto P>
inline constexpr Staged staged{Compiler{P.view()}};

template <auto P>
inline constexpr Frozen<staged<P>.size> program{staged<P>.data, staged<P>.size};

template <auto P>
inline constexpr History history{program<P>};

// A byte graph can have variable byte length but fixed width in leading
// bytes (all bytes except 0x80..0xbf). This is common after UTF-8 lowering.
// Require a narrow set of final leads and a mandatory leading first byte.
// The proof and the scan use identical byte predicates even on raw input.
template <auto P>
struct LeadTail {
  static constexpr auto& p = program<P>;
  Bits final{};
  int literal = -1;
  size_t width = 0;

  consteval LeadTail() {
    auto head = p.code[p.entry];
    if (head.op != Op::byte || p.sets[head.a].words[2]) return;
    std::array<unsigned short, p.code.size()> widths{};
    for (size_t i = 1; i < p.code.size(); ++i) {
      auto n = p.code[i];
      if (size_t(n.b) >= i) return;
      widths[i] = widths[n.b];
      if (n.op == Op::alt || n.op == Op::lazy) {
        if (size_t(n.a) >= i || widths[n.a] != widths[i]) return;
      } else if (n.op == Op::byte) {
        const auto& w = p.sets[n.a].words;
        if (w[2] && (w[0] | w[1] | w[3])) return;
        if (!w[2] && !widths[i])
          for (int j = 0; j < 4; ++j) final.words[j] |= w[j];
        widths[i] += !w[2];
      }
    }
    unsigned count = 0;
    for (auto w : final.words) count += std::popcount(w);
    if (!count || count > 64) return;
    width = widths[p.entry];
    if (count == 1) literal = Interval(final).lo;
  }

  constexpr size_t next(const auto&, View text, size_t start) const {
    if (width > text.size() - start) return View::npos;
    for (auto i = start + width - 1; i < text.size();) {
      auto hit = i;
      if (literal >= 0) {
        hit = text.find(char(literal), i);
        if (hit == View::npos) break;
      } else {
        while (hit < text.size() &&
               !final.has(static_cast<unsigned char>(text[hit])))
          ++hit;
        if (hit == text.size()) break;
      }
      i = hit + 1;
      // The graph is acyclic. Bound reverse work even on a malformed
      // string containing arbitrarily many continuation bytes.
      auto begin = hit;
      auto left = width - 1;
      while (left && begin > start && hit - begin < p.code.size()) {
        auto c = static_cast<unsigned char>(text[--begin]);
        left -= (c & 0xc0) != 0x80;
      }
      if (!left &&
          p.sets[p.code[p.entry].a].has(static_cast<unsigned char>(text[begin])))
        return begin;
    }
    return View::npos;
  }
};

// Specialize small fixed-width patterns into independent byte tests.
// Positions of captures (including the last iteration of a repeated
// group) can be resolved at compile time.
template <auto P>
struct Fixed {
  static constexpr auto& p = program<P>;
  static constexpr auto sets = [] {
    std::array<int, p.length> result{};
    size_t pos = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte) result[pos++] = n.a;
    }
    return result;
  }();
  std::array<size_t, 2 * p.names.size()> offsets{};
  bool begin = false, end = false, possible = true;

  consteval Fixed() {
    offsets.fill(View::npos);
    size_t pos = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte) ++pos;
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size()))
          throw Error{0, "invalid static tag"};
        offsets[n.a] = pos;
      }
      if (n.op == Op::begin) {
        begin = true;
        possible &= pos == 0;
      }
      if (n.op == Op::end) {
        end = true;
        possible &= pos == p.length;
      }
    }
  }

  template <size_t I>
  constexpr bool check(unsigned char c) const {
    constexpr int id = sets[I];
    constexpr Interval range(p.sets[id]);
    if constexpr (range.hi >= 0)
      return unsigned(c - range.lo) <= unsigned(range.hi - range.lo);
    else
      return p.sets[id].has(c);
  }

  template <size_t... I>
  constexpr bool accepts(View s, size_t start, std::index_sequence<I...>) const {
    return (check<I>(static_cast<unsigned char>(s[start + I])) && ...);
  }

  // Full matches never need a candidate filter. Keep this path small
  // enough to inline into callers even when the search plan grows.
  constexpr bool full(View s) const {
    return possible && s.size() == p.length &&
           accepts(s, 0, std::make_index_sequence<p.length>{});
  }

  constexpr size_t locate(View s, Mode mode, size_t start) const {
    if (!possible || s.size() < p.length ||
        (mode == Mode::full && s.size() != p.length))
      return View::npos;
    auto last = mode == Mode::search && !begin ? s.size() - p.length : 0;
    if (end) start = std::max(start, s.size() - p.length);
    constexpr auto filter = fixed_filter(p);
    for (; start <= last; ++start) {
      if (mode == Mode::search && !begin && !end) {
#if defined(REXC_DETAIL_NEON)
        // Fixed constraints bypass dynamic filter dispatch.
        if constexpr (filter.gap >= 3 && !filter.fold) {
          if (!std::is_constant_evaluated()) {
            auto hit =
                scan_pair<false>(s, start + filter.offset, last + filter.offset,
                                 filter.byte, filter.second, filter.gap);
            if (hit == View::npos) return hit;
            start = hit - filter.offset;
          } else
            start = filter.next(s, start, last);
        } else
#endif
          start = filter.next(s, start, last);
        if (start == View::npos) return start;
      }
      if (accepts(s, start, std::make_index_sequence<p.length>{})) return start;
    }
    return View::npos;
  }

  [[gnu::always_inline]] constexpr void capture(View s, size_t pos,
                                                Capture* out) const {
    if (pos == View::npos) return;
    out[0] = s.substr(pos, p.length);
    for (size_t i = 2; i < offsets.size(); i += 2)
      if (offsets[i] != View::npos)
        out[i / 2] = s.substr(pos + offsets[i], offsets[i + 1] - offsets[i]);
  }
};

template <auto P>
inline constexpr Fixed<P> fixed{};

// The static run matcher can index the entire byte alphabet directly.
// This avoids a variable word selection and shift on every input byte.
template <auto P>
struct RunTable {
  bool member[256]{};
  unsigned char masks[16]{};
  bool ascii = true;

  consteval RunTable() {
    constexpr auto& p = program<P>;
    for (int c = 0; c < 256; ++c) {
      member[c] = p.sets[p.run_set].has(c);
      if (!member[c]) continue;
      if (c >= 128)
        ascii = false;
      else
        masks[c & 15] |= 1u << (c >> 4);
    }
  }

  constexpr bool has(unsigned char c) const { return member[c]; }
};

#if defined(REXC_DETAIL_AVX2)
// A contiguous interval and one extra byte fit in two vector predicates.
// Bias to the signed minimum to use a single signed range comparison.
struct RangePlusByte {
  int lo = 0, hi = -1, extra = -1;

  consteval explicit RangePlusByte(Bits set) {
    Interval all(set);
    if (all.lo == 256 || all.hi >= 0) return;
    for (int i = 255; i >= 0; --i)
      if (set.has(i)) {
        set.words[i / 64] &= ~(std::uint64_t(1) << (i % 64));
        Interval rest(set);
        if (rest.hi >= 0) {
          lo = rest.lo;
          hi = rest.hi;
          extra = i;
        }
        break;
      }
  }

  [[gnu::always_inline]] size_t locate(View s, size_t start) const {
    if (start >= s.size()) return View::npos;
    if (s.size() >= 32) {
      for (;;) {
        auto base = std::min(s.size() - 32, start);
        auto x = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + base));
        auto biased = _mm256_add_epi8(x, _mm256_set1_epi8(char(128 - lo)));
        auto range =
            _mm256_cmpgt_epi8(_mm256_set1_epi8(char(hi - lo + 1 - 128)), biased);
        auto one = _mm256_cmpeq_epi8(x, _mm256_set1_epi8(char(extra)));
        auto mask = unsigned(_mm256_movemask_epi8(_mm256_or_si256(range, one))) &
                    (~0u << (start - base));
        if (mask) return base + std::countr_zero(mask);
        start = base + 32;
        if (start == s.size()) return View::npos;
      }
    }
    for (; start < s.size(); ++start) {
      auto c = static_cast<unsigned char>(s[start]);
      if ((c >= lo && c <= hi) || c == extra) return start;
    }
    return View::npos;
  }
};
#elif defined(REXC_DETAIL_NEON)
// One two-register table is enough for classes contained in a
// 32-byte band. Out-of-band NEON table indices produce zero.
struct NarrowClass {
  int lo = 256;
  std::uint8_t values[32]{};

  consteval explicit NarrowClass(const Bits& set) {
    for (int c = 0; c < 256; ++c)
      if (set.has(c)) {
        if (lo == 256) lo = c;
        if (c - lo >= 32) {
          lo = 256;
          return;
        }
        values[c - lo] = 255;
      }
  }

  size_t locate(View s, size_t i) const {
    if (i >= s.size()) return View::npos;
    auto table = vld1q_u8_x2(values);
    auto test = [&](size_t pos) {
      auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + pos));
      return vqtbl2q_u8(table, vsubq_u8(v, vdupq_n_u8(lo)));
    };
    for (; s.size() - i >= 64; i += 64) {
      auto a = vorrq_u8(test(i), test(i + 16));
      auto b = vorrq_u8(test(i + 32), test(i + 48));
      if (vmaxvq_u8(vorrq_u8(a, b))) break;
    }
    for (; s.size() - i >= 16; i += 16) {
      auto bits = vget_lane_u64(
          vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(test(i)), 4)), 0);
      if (bits) return i + std::countr_zero(bits) / 4;
    }
    for (; i < s.size(); ++i) {
      auto index = unsigned(static_cast<unsigned char>(s[i]) - lo);
      if (index < 32 && values[index]) return i;
    }
    return View::npos;
  }
};
#endif

template <auto P>
inline constexpr RunTable<P> run_table{};

template <auto P>
inline constexpr auto suffix_table = [] {
  constexpr Suffix suffix(program<P>);
  std::array<unsigned char, 256> result{};
  for (int i = 0; i < 256; ++i) result[i] = program<P>.sets[suffix.body].has(i);
  return result;
}();

}  // namespace rexc::detail

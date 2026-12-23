#pragma once
#include "../base/util.hh"
#include "scan.hh"

namespace rexc::detail {

// Two fixed alternatives. Unequal short branches use ordered direct checks.
// Equal-width short pairs use a two-bit membership
// mask. For longer branches, four literal probes per branch remove the
// dense stream of false positives on small alphabets.
struct FixedPair {
  int heads[2]{};
  size_t length = 0;
  unsigned widths[2]{};
  int short_sets[2][8]{};
  unsigned char x[2][4]{}, offset[2][4]{};

  bool build(const Program& p) {
    auto root = p.code[p.entry];
    if (root.op == Op::alt && p.names.size() == 1 && p.min_bytes == 1) {
      for (int j = 0; j < 2; ++j) {
        for (int i = j ? root.b : root.a; i; i = p.code[i].b) {
          auto n = p.code[i];
          if (n.op != Op::byte || widths[j] == 8) return false;
          short_sets[j][widths[j]++] = n.a;
        }
        if (!widths[j]) return false;
      }
      length = 1;
      return true;
    }
    if (root.op != Op::alt || p.names.size() != 1 || p.min_bytes < 2 ||
        p.min_bytes > 64)
      return false;
    heads[0] = root.a;
    heads[1] = root.b;
    length = p.min_bytes;
    for (int j = 0; j < 2; ++j) {
      int pc = heads[j], k = 0;
      for (size_t i = 0; i < length; ++i) {
        auto n = p.code[pc];
        if (n.op != Op::byte) return false;
        if (length > 2 && k < 4) {
          Interval r(p.sets[n.a]);
          if (r.lo == r.hi) {
            offset[j][k] = i;
            x[j][k++] = r.lo;
          }
        }
        pc = n.b;
      }
      if (pc || (length != 2 && k < 4)) return false;
    }
    return true;
  }

  void classify(const Program& p, unsigned char* table) const {
    const auto a = p.code[heads[0]], b = p.code[heads[1]];
    Bits::expand_flags(table, p.sets[a.a], p.sets[b.a], p.sets[p.code[a.b].a],
                       p.sets[p.code[b.b].a]);
  }

  // Reuse the program's predicates by index. Test the preferred
  // arm to completion before trying the second at the same position.
  Capture short_search(const Program& p, View s) const {
    for (size_t i = 0; i < s.size(); ++i) {
      for (int j = 0; j < 2; ++j) {
        const auto width = widths[j];
        if (width > s.size() - i) continue;
        unsigned k = 0;
        while (
            p.sets[short_sets[j][k]].has(static_cast<unsigned char>(s[i + k]))) {
          if (++k == width) return s.substr(i, width);
        }
      }
    }
    return {};
  }

  Capture search(const Program& p, const unsigned char* table, View s) const {
    if (s.size() < length) return {};
    if (length == 1) return short_search(p, s);
    size_t pos = 0, last = s.size() - length;
    if (length == 2) {
      while (pos <= last) {
        unsigned a = table[(unsigned char)s[pos]];
        if (a & (table[(unsigned char)s[pos + 1]] >> 2)) {
          return s.substr(pos, 2);
        } else
          ++pos;
      }
      return {};
    }
    auto check = [&](size_t i) {
      for (int pc : heads) {
        size_t at = i;
        while (pc && p.sets[p.code[pc].a].has((unsigned char)s[at++]))
          pc = p.code[pc].b;
        if (!pc) return true;
      }
      return false;
    };
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
#ifdef REXC_DETAIL_NEON
    constexpr size_t width = 16;
    auto candidates = [&](const char* ptr, int j) {
      auto eq = [&](int k) {
        return vceqq_u8(
            vld1q_u8(reinterpret_cast<const uint8_t*>(ptr + offset[j][k])),
            vdupq_n_u8(x[j][k]));
      };
      return vandq_u8(vandq_u8(eq(0), eq(1)), vandq_u8(eq(2), eq(3)));
    };
#else
    constexpr size_t width = 32;
    auto candidates = [&](const char* ptr, int j) {
      auto eq = [&](int k) {
        return _mm256_cmpeq_epi8(
            _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(ptr + offset[j][k])),
            _mm256_set1_epi8(x[j][k]));
      };
      return _mm256_and_si256(_mm256_and_si256(eq(0), eq(1)),
                              _mm256_and_si256(eq(2), eq(3)));
    };
#endif
    for (size_t base = 0; base <= last && last - base >= width - 1;
         base += width) {
      auto a = candidates(s.data() + base, 0),
           b = candidates(s.data() + base, 1);
#ifdef REXC_DETAIL_NEON
      auto bits = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(
                                    vreinterpretq_u16_u8(vorrq_u8(a, b)), 4)),
                                0) &
                  0x1111111111111111ULL;
      constexpr int scale = 4;
#else
      auto bits = unsigned(_mm256_movemask_epi8(_mm256_or_si256(a, b)));
      constexpr int scale = 1;
#endif
      for (; bits; bits &= bits - 1) {
        size_t i = base + base::countr_zero(bits) / scale;
        if (i >= pos && check(i)) {
          return s.substr(i, length);
        }
      }
      pos = base::max(pos, base + width);
    }
#endif
    while (pos <= last) {
      if (check(pos)) {
        return s.substr(pos, length);
      } else
        ++pos;
    }
    return {};
  }
};

}  // namespace rexc::detail

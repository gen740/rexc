#pragma once
#include "scan.hh"

namespace rexc::detail {

// Two alternatives with a fixed three-byte constraint at the same
// displacement. Preserve source order by returning the earliest lane
// and leaving the actual branch decision to the original verifier.
struct TripleKeys {
  unsigned char key[2][3]{};
  bool ready = false;

  constexpr bool add(const auto& p, int pc, int arm, size_t offset = 0) {
    for (size_t j = 0; j < offset + 3;) {
      auto n = p.code[pc];
      pc = n.b;
      if (n.op == Op::save) continue;
      if (n.op != Op::byte) return false;
      if (j >= offset) {
        Interval r(p.sets[n.a]);
        if (r.lo != r.hi) return false;
        key[arm][j - offset] = r.lo;
      }
      ++j;
    }
    return true;
  }

  size_t next(View s, size_t pos) const {
    if (pos >= s.size()) return View::npos;
#if defined(REXC_DETAIL_NEON)
    auto mask = [&](const char* p) {
      auto eq = [&](int j, int i) {
        return vceqq_u8(vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + j)),
                        vdupq_n_u8(key[i][j]));
      };
      auto arm = [&](int i) {
        return vandq_u8(vandq_u8(eq(0, i), eq(1, i)), eq(2, i));
      };
      return vorrq_u8(arm(0), arm(1));
    };
    for (; s.size() - pos >= 34; pos += 32) {
      auto p = s.data() + pos;
      auto x = mask(p), y = mask(p + 16);
      if (vmaxvq_u8(vorrq_u8(x, y))) {
        auto bits = [](uint8x16_t v) {
          return vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0);
        };
        auto a = bits(x);
        return pos + (a ? std::countr_zero(a) / 4
                        : 16 + std::countr_zero(bits(y)) / 4);
      }
    }
#elif defined(REXC_DETAIL_AVX2)
    for (; s.size() - pos >= 34; pos += 32) {
      auto eq = [&](int j, int i) {
        auto v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + pos + j));
        return _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(key[i][j])));
      };
      auto arm = [&](int i) {
        return _mm256_and_si256(_mm256_and_si256(eq(0, i), eq(1, i)), eq(2, i));
      };
      auto bits =
          unsigned(_mm256_movemask_epi8(_mm256_or_si256(arm(0), arm(1))));
      if (bits) return pos + std::countr_zero(bits);
    }
#endif
    for (; s.size() - pos >= 3; ++pos)
      for (auto& k : key)
        if (s[pos] == char(k[0]) && s[pos + 1] == char(k[1]) &&
            s[pos + 2] == char(k[2]))
          return pos;
    return View::npos;
  }
};

}  // namespace rexc::detail

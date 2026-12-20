#pragma once
#include "../scan/scan.hh"
#include "utf8_lower.hh"

namespace rexc::unicode::impl {

// Verify UTF-8 inside a loop that admits every non-ASCII scalar. Exclude
// forbidden ASCII, C0/C1 and F5..FF by one bitmap, then check both the
// continuation positions and the four exceptional second-byte intervals.
struct Utf8Run {
  detail::Bits reject;

  constexpr Utf8Run() {
    reject.range(192, 193);
    reject.range(245, 255);
  }

  size_t skip(detail::View text, size_t pos) const {
    const auto begin = pos;
#ifdef REXC_DETAIL_NEON
    auto prev = vdupq_n_u8(0);
    for (; text.size() - pos >= 16; pos += 16) {
      auto q = text.data() + pos;
      auto x = vld1q_u8(reinterpret_cast<const std::uint8_t*>(q));
      auto p = vextq_u8(prev, x, 15);
      auto expect = vcgeq_u8(p, vdupq_n_u8(192)) |
                    vcgeq_u8(vextq_u8(prev, x, 14), vdupq_n_u8(224)) |
                    vcgeq_u8(vextq_u8(prev, x, 13), vdupq_n_u8(240));
      auto actual = vcltq_s8(vreinterpretq_s8_u8(x), vdupq_n_s8(-64));
      auto bad = detail::ByteMask{reject}.lanes(q) | (expect ^ actual);
      auto lo = vcltq_u8(x, vdupq_n_u8(160));
      auto hi = vcltq_u8(x, vdupq_n_u8(144));
      bad |= (vceqq_u8(p, vdupq_n_u8(224)) & lo) |
             (vceqq_u8(p, vdupq_n_u8(237)) & ~lo) |
             (vceqq_u8(p, vdupq_n_u8(240)) & hi) |
             (vceqq_u8(p, vdupq_n_u8(244)) & ~hi);
      if (vmaxvq_u8(bad)) break;
      prev = x;
    }
#elif defined(REXC_DETAIL_AVX2)
    unsigned carry = 0;
    for (; text.size() - pos >= 33; pos += 32) {
      auto q = text.data() + pos;
      auto p = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(q));
      auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(q + 1));
      auto lt = [](__m256i v, int n) {
        return _mm256_cmpgt_epi8(_mm256_set1_epi8(char(n)), v);
      };
      auto lead = [&](int n) {
        return unsigned(_mm256_movemask_epi8(_mm256_andnot_si256(lt(p, n), p)));
      };
      auto bad = [&](int prefix, __m256i mask) {
        return _mm256_and_si256(
            _mm256_cmpeq_epi8(p, _mm256_set1_epi8(char(prefix))), mask);
      };
      auto lo = lt(x, 160), hi = lt(x, 144), ones = _mm256_set1_epi8(-1);
      auto invalid = _mm256_or_si256(
          _mm256_or_si256(bad(224, lo), bad(237, _mm256_xor_si256(lo, ones))),
          _mm256_or_si256(bad(240, hi), bad(244, _mm256_xor_si256(hi, ones))));
      auto expect = carry | (std::uint64_t(lead(192)) << 1) |
                    (std::uint64_t(lead(224)) << 2) |
                    (std::uint64_t(lead(240)) << 3);
      auto actual = unsigned(_mm256_movemask_epi8(lt(p, 192)));
      if (unsigned(expect) != actual || _mm256_movemask_epi8(invalid) ||
          detail::ByteMask{reject}.mask(q))
        break;
      carry = unsigned(expect >> 32);
    }
#else
    (void)text;
#endif
    // Do not consume a scalar that crosses into the failing block.
    if (pos == begin) return pos;
    auto last = pos - 1;
    while ((text[last] & 192) == 128) --last;
    auto lead = static_cast<unsigned char>(text[last]);
    unsigned n = 1 + (lead >= 192) + (lead >= 224) + (lead >= 240);
    return pos - last == n ? pos : last;
  }
};

}  // namespace rexc::unicode::impl

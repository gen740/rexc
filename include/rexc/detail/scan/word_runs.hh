#pragma once
#include "../base/util.hh"
#include "scan.hh"

namespace rexc::detail {

// Each bit describes a word byte. The two nibble tables encode the
// ASCII word predicate, including '_' and excluding bytes above 127.
struct WordRuns {
  static unsigned mask(const char* ptr) {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    alignas(16) static constexpr unsigned char low[16] = {
        0x2c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c,
        0x7c, 0x7c, 0x78, 0x50, 0x50, 0x50, 0x50, 0x58};
    alignas(16) static constexpr unsigned char high[16] = {0,  0, 0,  4,
                                                           16, 8, 64, 32};
#endif
#if defined(REXC_DETAIL_AVX2)
    auto table = [](const unsigned char* t) {
      return _mm256_broadcastsi128_si256(
          _mm_load_si128(reinterpret_cast<const __m128i*>(t)));
    };
    auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(ptr));
    auto a = _mm256_shuffle_epi8(table(low), v);
    auto b = _mm256_shuffle_epi8(
        table(high),
        _mm256_and_si256(_mm256_srli_epi16(v, 4), _mm256_set1_epi8(15)));
    return ~unsigned(_mm256_movemask_epi8(
        _mm256_cmpeq_epi8(_mm256_and_si256(a, b), _mm256_setzero_si256())));
#elif defined(REXC_DETAIL_NEON)
    auto block = [&](const char* p) {
      auto v = vld1q_u8(reinterpret_cast<const uint8_t*>(p));
      auto a = vqtbl1q_u8(vld1q_u8(low), vandq_u8(v, vdupq_n_u8(15)));
      auto b = vqtbl1q_u8(vld1q_u8(high), vshrq_n_u8(v, 4));
      const uint8x16_t bits = {1, 2, 4, 8, 16, 32, 64, 128,
                               1, 2, 4, 8, 16, 32, 64, 128};
      return vandq_u8(vtstq_u8(a, b), bits);
    };
    auto v = vpaddq_u8(block(ptr), block(ptr + 16));
    v = vpaddq_u8(v, v);
    return vgetq_lane_u32(vreinterpretq_u32_u8(vpaddq_u8(v, v)), 0);
#else
    unsigned bits = 0;
    for (int i = 0; i < 32; ++i)
      bits |= unsigned(word(static_cast<unsigned char>(ptr[i]))) << i;
    return bits;
#endif
  }

  // Range iteration resumes immediately after a complete word.
  static Capture next(View text, size_t start, size_t minimum) {
    Capture result;
    each(text.substr(start), minimum, [&](size_t at, size_t len) {
      result = text.substr(start + at, len);
      return true;
    });
    return result;
  }

  // Existence needs no word endpoints. After each full packet the
  // carry is the length of its open run. An overlapping last packet
  // covers the tail without reading beyond the line.
  static bool contains(View text, size_t minimum) {
    if (minimum < 16 || text.size() < 32)
      return each(text, minimum, [](size_t, size_t) { return true; });
    size_t carry = 0;
    for (size_t i = 0; i < text.size(); i += 32) {
      size_t n = base::min<size_t>(32, text.size() - i);
      unsigned bits = mask(text.data() + i + n - 32) >> (32 - n);
      size_t prefix = base::countr_one(bits);
      if (prefix + carry >= minimum) return true;
      if (minimum <= 32) {
        auto runs = bits & (bits >> 1);
        runs &= runs >> 2;
        runs &= runs >> 4;
        runs &= runs >> 8;
        if (runs & (runs >> (minimum - 16))) return true;
      }
      if (n < 32) break;
      carry = prefix == 32 ? carry + 32 : base::countl_one(bits);
    }
    return false;
  }

  // Check a run that straddles blocks once. Within a block, intersect
  // shifted masks to discard short runs before visiting their end bits.
  template <class F>
  static bool each(View text, size_t minimum, F emit) {
    size_t pos = 0, begin = 0;
    for (; text.size() - pos >= 32; pos += 32) {
      unsigned bits = mask(text.data() + pos);
      if (bits == ~0u) continue;
      unsigned prefix = base::countr_one(bits);
      if (pos + prefix - begin >= minimum && emit(begin, pos + prefix - begin))
        return true;
      begin = pos + 32 - base::countl_one(bits);
      if (minimum > 30) continue;
      unsigned ends = bits & ~(bits >> 1) & 0x7fffffff;
      if (minimum >= 8) {
        unsigned two = bits & (bits << 1), four = two & (two << 2);
        ends &= four & (four << 4);
      }
      // The first run and any trailing open run are handled separately.
      ends &= ~((1u << prefix) - 1);
      while (ends) {
        unsigned end = 1 + base::countr_zero(ends);
        unsigned len = base::countl_one(bits << (32 - end));
        if (len >= minimum && emit(pos + end - len, len)) return true;
        ends &= ends - 1;
      }
    }
    for (; pos < text.size(); ++pos) {
      if (word(static_cast<unsigned char>(text[pos]))) continue;
      if (pos - begin >= minimum && emit(begin, pos - begin)) return true;
      begin = pos + 1;
    }
    return text.size() - begin >= minimum && emit(begin, text.size() - begin);
  }
};

}  // namespace rexc::detail

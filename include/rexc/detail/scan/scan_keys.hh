#pragma once
#include "scan_alternatives.hh"

namespace rexc::detail {

// Necessary two-byte keys. Ignoring bit 5 merges ASCII case variants
// and occasionally admits extra candidates. The caller verifies every hit.
struct PairKeys {
  Alternatives::PrefixFilter lut;
  static constexpr size_t capacity = 64;
  unsigned char x[capacity]{}, y[capacity]{};
  bool fold = true;
  size_t count = 0;

  bool add(unsigned a, unsigned b) {
    if (fold) {
      a |= 32;
      b |= 32;
    }
    if (count > capacity) return false;
    for (size_t i = 0; i < count; ++i)
      if (x[i] == a && y[i] == b) return true;
    if (count == capacity) {
      ++count;
      return false;
    }
    // Bucket collisions only add candidates. The trie or ordered
    // branch verifier still checks every byte before accepting.
    auto bit = 1u << (count % 8);
    for (int j = 0; j < 2; ++j) {
      auto byte = j ? b : a;
      lut.low[j][byte & 15] |= bit;
      lut.high[j][byte >> 4] |= bit;
      if (fold) lut.high[j][(byte >> 4) ^ 2] |= bit;
    }
    x[count] = a;
    y[count++] = b;
    return true;
  }

  bool active() const { return count && count <= capacity; }

  template <size_t gap = 1>
  size_t next(View s, size_t pos) const {
    if (pos >= s.size() || s.size() - pos <= gap) return View::npos;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
    if (count >= 3) {
      constexpr auto width = Alternatives::PrefixFilter::width;
      for (; s.size() - pos >= width + gap; pos += width) {
        std::uint8_t bits[width];
        if (auto mask = lut.candidates(s.data() + pos, bits, gap)) {
          auto lane = std::countr_zero(mask);
#ifdef REXC_DETAIL_NEON
          lane /= 4;
#endif
          return pos + lane;
        }
      }
    }
#endif
    return fold ? scan<true, gap>(s, pos) : scan<false, gap>(s, pos);
  }

  template <bool Fold, size_t gap>
  size_t scan(View s, size_t pos) const {
    if (count == 1)
      return scan_pair<false, Fold>(s, pos, s.size() - gap - 1, x[0], y[0], gap);
    if (count == 2) {
#if defined(REXC_DETAIL_NEON)
      auto match = [&](const std::uint8_t* p) {
        auto a = vorrq_u8(vld1q_u8(p), vdupq_n_u8(Fold ? 32 : 0));
        auto b = vorrq_u8(vld1q_u8(p + gap), vdupq_n_u8(Fold ? 32 : 0));
        auto eq = [&](int j) {
          return vandq_u8(vceqq_u8(a, vdupq_n_u8(x[j])),
                          vceqq_u8(b, vdupq_n_u8(y[j])));
        };
        return vorrq_u8(eq(0), eq(1));
      };
      for (; s.size() - pos >= 32 + gap; pos += 32) {
        auto p = reinterpret_cast<const std::uint8_t*>(s.data() + pos);
        auto a = match(p), b = match(p + 16);
        if (vmaxvq_u8(vorrq_u8(a, b))) {
          auto bits = [](uint8x16_t v) {
            return vget_lane_u64(
                vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0);
          };
          auto lo = bits(a);
          return pos + (lo ? std::countr_zero(lo) / 4
                           : 16 + std::countr_zero(bits(b)) / 4);
        }
      }
#elif defined(REXC_DETAIL_AVX2)
      auto match = [&](const char* p) {
        auto load = [](const char* t) {
          return _mm256_or_si256(
              _mm256_loadu_si256(reinterpret_cast<const __m256i*>(t)),
              _mm256_set1_epi8(Fold ? 32 : 0));
        };
        auto a = load(p), b = load(p + gap);
        auto eq = [&](int j) {
          return _mm256_and_si256(_mm256_cmpeq_epi8(a, _mm256_set1_epi8(x[j])),
                                  _mm256_cmpeq_epi8(b, _mm256_set1_epi8(y[j])));
        };
        return _mm256_or_si256(eq(0), eq(1));
      };
      for (; s.size() - pos >= 64 + gap; pos += 64) {
        auto p = s.data() + pos;
        auto a = match(p), b = match(p + 32);
        if (_mm256_movemask_epi8(_mm256_or_si256(a, b))) {
          auto bits = unsigned(_mm256_movemask_epi8(a)) |
                      (std::uint64_t(unsigned(_mm256_movemask_epi8(b))) << 32);
          return pos + std::countr_zero(bits);
        }
      }
#endif
    }
    // Limit the lookahead of each stream when keys have unequal density.
    for (; s.size() - pos > gap;) {
      size_t stop = pos + std::min<size_t>(256, s.size() - pos - gap),
             best = stop;
      for (size_t i = 0; i < count && best > pos; ++i)
        best = std::min(
            best, scan_pair<false, Fold>(s, pos, best - 1, x[i], y[i], gap));
      if (best < stop) return best;
      pos = stop;
    }
    return View::npos;
  }
};

}  // namespace rexc::detail

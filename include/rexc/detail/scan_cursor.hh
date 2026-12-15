#pragma once
#include "scan.hh"

namespace rexc::detail {

// Keep unconsumed literal candidates from a block in the iterator. Offsets
// belong to the original subject. Discard overlapping hits when advancing past a
// match.
struct LiteralCursor {
  size_t resume = 0;
  std::uint64_t bits = 0;

#if defined(REXC_DETAIL_AVX2)
  // After a nonempty greedy run, the byte at its end is a separator.
  // Keep membership bits for the unconsumed lanes in the current block.
  View run(View s, size_t pos, const auto& set) {
    if (pos >= s.size()) return {};
    ++pos;
    // resume is one past the loaded block. A run may span any number of
    // complete blocks before we encounter its first nonmember.
    size_t start = View::npos;
    for (;;) {
      if (pos >= resume) {
        if (s.size() - pos < 32) break;
        auto v =
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s.data() + pos));
        auto nibble = _mm256_set1_epi8(15);
        auto table = _mm256_broadcastsi128_si256(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(set.masks)));
        auto hi = _mm256_and_si256(_mm256_srli_epi16(v, 4), nibble);
        auto lo = _mm256_and_si256(v, nibble);
        auto flags = _mm256_broadcastsi128_si256(
            _mm_setr_epi8(1, 2, 4, 8, 16, 32, 64, -128, 0, 0, 0, 0, 0, 0, 0, 0));
        auto members = _mm256_and_si256(_mm256_shuffle_epi8(table, lo),
                                        _mm256_shuffle_epi8(flags, hi));
        bits = unsigned(~_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(members, _mm256_setzero_si256())));
        resume = pos + 32;
      }
      auto lanes = unsigned(bits) >> (pos - (resume - 32));
      if (start == View::npos) {
        if (!lanes) {
          pos = resume;
          continue;
        }
        auto skip = std::countr_zero(lanes);
        pos += skip;
        start = pos;
        lanes >>= skip;
      }
      pos += std::countr_one(lanes);
      if (pos < resume) return s.substr(start, pos - start);
    }
    if (start == View::npos) {
      while (pos < s.size() && !set.has(static_cast<unsigned char>(s[pos])))
        ++pos;
      start = pos;
    }
    while (pos < s.size() && set.has(static_cast<unsigned char>(s[pos]))) ++pos;
    return s.substr(start, pos - start);
  }

  // Test two mandatory bytes, retaining later candidates for find_all.
  size_t pair(View s, size_t start, View word, size_t gap) {
    if (s.size() - start < word.size()) return View::npos;
    auto last = s.size() - word.size();
    const auto minimum = start;
    for (;;) {
      while (bits) {
        auto i = resume - 64 + std::countr_zero(bits);
        bits &= bits - 1;
        if (i < minimum) continue;
        // The two selected bytes already match. Check the only
        // remaining byte inline for a three-byte token.
        if (word.size() == 3) {
          if (s[i + 3 - gap] == word[3 - gap]) return i;
        } else if (s.substr(i, word.size()) == word)
          return i;
      }
      start = std::max(start, resume);
      if (start > last) return View::npos;
      if (last - start < 63) {
        if (last - start >= 31) {
          auto eq = [&](size_t k) {
            return _mm256_cmpeq_epi8(
                _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(s.data() + start + k)),
                _mm256_set1_epi8(word[k]));
          };
          auto candidates =
              unsigned(_mm256_movemask_epi8(_mm256_and_si256(eq(0), eq(gap))));
          for (; candidates; candidates &= candidates - 1) {
            auto at = start + std::countr_zero(candidates);
            if (s.substr(at, word.size()) == word) return at;
          }
          start += 32;
          if (start > last) return View::npos;
        }
        return s.find(word, start);
      }
      auto mask = [&](const char* p) {
        auto eq = [&](size_t i) {
          return _mm256_cmpeq_epi8(
              _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)),
              _mm256_set1_epi8(word[i]));
        };
        return _mm256_and_si256(eq(0), eq(gap));
      };
      do {
        auto p = s.data() + start;
        auto a = mask(p), b = mask(p + 32);
        start += 64;
        if (_mm256_movemask_epi8(_mm256_or_si256(a, b))) {
          bits = unsigned(_mm256_movemask_epi8(a)) |
                 (std::uint64_t(unsigned(_mm256_movemask_epi8(b))) << 32);
          resume = start;
          break;
        }
      } while (start <= last && last - start >= 63);
    }
  }
#endif

  template <bool Fold = false>
  size_t next(View s, size_t start, const char* word) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
#ifdef REXC_DETAIL_NEON
    constexpr unsigned width = 16, stride = 4;
#else
    constexpr unsigned width = 32, stride = 1;
#endif
    for (;;) {
      if (bits) {
        auto lane = std::countr_zero(bits) / stride;
        bits &= bits - 1;
        auto hit = resume - width + lane;
        if (hit >= start) return hit;
        continue;
      }
      start = std::max(start, resume);
      if (s.size() - start < width + 2) break;
#ifdef REXC_DETAIL_NEON
      auto ptr = reinterpret_cast<const std::uint8_t*>(s.data() + start);
      auto eq = [&](int j) {
        auto v = vld1q_u8(ptr + j);
        if constexpr (Fold) v = vorrq_u8(v, vdupq_n_u8(32));
        return vceqq_u8(v, vdupq_n_u8(word[j]));
      };
      auto matches = vandq_u8(vandq_u8(eq(0), eq(1)), eq(2));
      bits =
          vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(matches), 4)),
              0) &
          0x1111111111111111ULL;
#else
      auto eq = [&](int j) {
        auto v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + start + j));
        if constexpr (Fold) v = _mm256_or_si256(v, _mm256_set1_epi8(32));
        return _mm256_cmpeq_epi8(v, _mm256_set1_epi8(word[j]));
      };
      auto matches = _mm256_and_si256(_mm256_and_si256(eq(0), eq(1)), eq(2));
      bits = unsigned(_mm256_movemask_epi8(matches));
#endif
      resume = start + width;
    }
#endif
    if constexpr (Fold) {
      for (; s.size() - start >= 3; ++start)
        if ((s[start] | 32) == word[0] && (s[start + 1] | 32) == word[1] &&
            (s[start + 2] | 32) == word[2])
          return start;
      return View::npos;
    }
    return s.find(View(word, 3), start);
  }
};

}  // namespace rexc::detail

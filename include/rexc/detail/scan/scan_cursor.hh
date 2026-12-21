#pragma once
#include "scan.hh"

namespace rexc::detail {

// Keep unconsumed literal candidates from a block in the iterator. Offsets
// belong to the original subject. Discard overlapping hits when advancing past a
// match.
struct LiteralCursor {
  size_t resume = 0;
  std::uint64_t bits = 0;

  // A delimiter fixes the right edge of a candidate. Keep the remaining
  // positions even when verification rejects a candidate inside the block.
  template <bool Pair>
  size_t delimiter(View s, size_t start, int a, int b = -1) {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    constexpr size_t width = 64;
#ifdef REXC_DETAIL_NEON
    if constexpr (!Pair) return sparse_byte(s, start, char(a));
#endif
    for (;;) {
      while (bits) {
        auto i = resume - width + std::countr_zero(bits);
        bits &= bits - 1;
        if (i >= start) return i;
      }
      start = std::max(start, resume);
      if (s.size() - start < width) break;
#ifdef REXC_DETAIL_AVX2
      auto mask = [&](size_t j) {
        auto v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + start + j));
        auto eq = _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(a)));
        if constexpr (Pair)
          eq = _mm256_or_si256(eq,
                               _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(b))));
        return unsigned(_mm256_movemask_epi8(eq));
      };
      bits = mask(0) | (std::uint64_t(mask(32)) << 32);
#else
      auto mask = [&](size_t j) {
        auto v = vld1q_u8(
            reinterpret_cast<const std::uint8_t*>(s.data() + start + j));
        auto eq = vceqq_u8(v, vdupq_n_u8(a));
        if constexpr (Pair) eq = vorrq_u8(eq, vceqq_u8(v, vdupq_n_u8(b)));
        return eq;
      };
      constexpr uint8x16_t weights = {1, 2, 4, 8, 16, 32, 64, 128,
                                      1, 2, 4, 8, 16, 32, 64, 128};
      auto lo =
          vpaddq_u8(vandq_u8(mask(0), weights), vandq_u8(mask(16), weights));
      auto hi =
          vpaddq_u8(vandq_u8(mask(32), weights), vandq_u8(mask(48), weights));
      auto packed = vpaddq_u8(lo, hi);
      bits = vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(packed, packed)), 0);
#endif
      resume = start + width;
    }
#endif
    if (start >= s.size()) return View::npos;
    if constexpr (Pair) return scan_pair<true>(s, start, s.size() - 1, a, b);
    return s.find(char(a), start);
  }

#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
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
#ifdef REXC_DETAIL_NEON
        bits = ByteMask{set.members}.mask(s.data() + pos);
#else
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
#endif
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
#endif

#ifdef REXC_DETAIL_AVX2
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
      auto save = [&](size_t at, __m256i a, __m256i b) {
        bits = unsigned(_mm256_movemask_epi8(a)) |
               (std::uint64_t(unsigned(_mm256_movemask_epi8(b))) << 32);
        resume = at + 64;
      };
      // Stay on two vectors for dense hits. After a miss, overlap the
      // tested block to align the first stream and probe 128 starts per
      // branch. Retain only the first nonempty half in the cursor.
      auto p = s.data() + start;
      auto a = mask(p), b = mask(p + 32);
      if (_mm256_movemask_epi8(_mm256_or_si256(a, b))) {
        save(start, a, b);
        continue;
      }
      start += 64;
      if (start > last) return View::npos;
      if (last - start >= 127) {
        start -= reinterpret_cast<std::uintptr_t>(s.data() + start) & 31;
        do {
          p = s.data() + start;
          auto a0 = mask(p), a1 = mask(p + 32);
          auto a2 = mask(p + 64), a3 = mask(p + 96);
          auto lo = _mm256_or_si256(a0, a1), hi = _mm256_or_si256(a2, a3);
          if (_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) {
            if (_mm256_movemask_epi8(lo))
              save(start, a0, a1);
            else
              save(start + 64, a2, a3);
            break;
          }
          start += 128;
        } while (start <= last && last - start >= 127);
        if (start > last) return View::npos;
      }
    }
  }
#endif

  template <bool Fold = false>
#ifdef REXC_DETAIL_NEON
  // Keep cached hits and short tails inline even with the 64-lane refill.
  [[gnu::always_inline]]
#endif
  size_t next(View s, size_t start, const char* word) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
#ifdef REXC_DETAIL_NEON
    constexpr unsigned width = 64;
#else
    constexpr unsigned width = 32;
#endif
    for (;;) {
      if (bits) {
        auto lane = std::countr_zero(bits);
        bits &= bits - 1;
        auto hit = resume - (width - lane);
        if (hit >= start) return hit;
        continue;
      }
      start = std::max(start, resume);
      if (s.size() - start < 34) break;
#ifdef REXC_DETAIL_NEON
      auto ptr = reinterpret_cast<const std::uint8_t*>(s.data() + start);
      auto block = [&](int at) {
        auto eq = [&](int j) {
          auto v = vld1q_u8(ptr + at + j);
          if constexpr (Fold) v = vorrq_u8(v, vdupq_n_u8(32));
          return vceqq_u8(v, vdupq_n_u8(word[j]));
        };
        return vandq_u8(vandq_u8(eq(0), eq(1)), eq(2));
      };
      // Pack four vectors into one bit per candidate start.
      constexpr uint8x16_t weights = {1, 2, 4, 8, 16, 32, 64, 128,
                                      1, 2, 4, 8, 16, 32, 64, 128};
      auto pair = [&](int at) {
        return vpaddq_u8(vandq_u8(block(at), weights),
                         vandq_u8(block(at + 16), weights));
      };
      // A half packet uses the upper 32 bits. Both masks count back
      // from resume, so an increment never has to remember the width.
      auto half = s.size() - start < width + 2;
      auto packed = half ? vpaddq_u8(vdupq_n_u8(0), pair(0))
                         : vpaddq_u8(pair(0), pair(32));
      resume = start + (half ? 32 : width);
      bits = vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(packed, packed)), 0);
#else
      auto eq = [&](int j) {
        auto v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + start + j));
        if constexpr (Fold) v = _mm256_or_si256(v, _mm256_set1_epi8(32));
        return _mm256_cmpeq_epi8(v, _mm256_set1_epi8(word[j]));
      };
      auto matches = _mm256_and_si256(_mm256_and_si256(eq(0), eq(1)), eq(2));
      bits = unsigned(_mm256_movemask_epi8(matches));
      resume = start + width;
#endif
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

#pragma once
#include <algorithm>
#include <bit>
#include <type_traits>
#if defined(__SSE2__) && !defined(REXC_DISABLE_SIMD)
#include <emmintrin.h>
#endif

#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
#include <arm_neon.h>
#define REXC_NEON_SCAN
#elif defined(__wasm_simd128__) && !defined(REXC_DISABLE_SIMD)
#include <wasm_simd128.h>
#define REXC_WASM_SCAN
#elif defined(__SSSE3__) && !defined(REXC_DISABLE_SIMD)
#include <immintrin.h>
#define REXC_SSSE3_SCAN
#endif

#include "compiler.hh"

namespace rexc::detail {

// A contiguous class needs just one unsigned subtraction and comparison.
struct Interval {
  int lo = 256, hi = -1;

  constexpr explicit Interval(Bits b) {
    int count = 0;
    for (int i = 0; i < 4; ++i) {
      auto w = b.words[i];
      if (!w) continue;
      lo = std::min(lo, 64 * i + std::countr_zero(w));
      hi = 64 * i + 63 - std::countl_zero(w);
      count += std::popcount(w);
    }
    if (count != hi - lo + 1) hi = -1;
  }
};

// For sparse delimiters, reduce eight independent equality masks before
// crossing from vector to scalar registers. Recheck a positive block in order.
constexpr size_t sparse_byte(View s, size_t i, char byte) {
#ifdef REXC_NEON_SCAN
  if (!std::is_constant_evaluated() && i < s.size()) {
    auto needle = vdupq_n_u8(byte);
    for (; s.size() - i >= 128; i += 128) {
      auto p = reinterpret_cast<const std::uint8_t*>(s.data() + i);
      auto pair = [&](int k) {
        return vorrq_u8(vceqq_u8(vld1q_u8(p + k), needle),
                        vceqq_u8(vld1q_u8(p + k + 16), needle));
      };
      if (vmaxvq_u8(vorrq_u8(vorrq_u8(pair(0), pair(32)),
                             vorrq_u8(pair(64), pair(96)))))
        break;
    }
  }
#endif
  return s.find(byte, i);
}

// With a gap, both bytes must match at their respective offsets. Without
// a gap, either byte starts a candidate. The caller bounds both loads.
template <bool Either, bool Fold = false>
inline size_t scan_pair(View s, size_t i, size_t last, int a, int b,
                        size_t gap = 0) {
  const char x = char(a), y = char(b);
  constexpr int bit = Fold ? 32 : 0;
#ifdef REXC_NEON_SCAN
  auto load = [](const std::uint8_t* p) {
    return vorrq_u8(vld1q_u8(p), vdupq_n_u8(Fold ? 32 : 0));
  };
#elif defined(REXC_SSSE3_SCAN)
  auto load = [](const char* p) {
    return _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)),
                        _mm_set1_epi8(Fold ? 32 : 0));
  };
#ifdef __AVX2__
  auto wide = [](const char* p) {
    return _mm256_or_si256(
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)),
        _mm256_set1_epi8(Fold ? 32 : 0));
  };
#endif
#elif defined(REXC_WASM_SCAN)
  auto load = [](const char* p) {
    return wasm_v128_or(wasm_v128_load(p), wasm_i8x16_splat(Fold ? 32 : 0));
  };
#endif
#if defined(REXC_NEON_SCAN) || defined(REXC_SSSE3_SCAN) || \
    defined(REXC_WASM_SCAN)
#if defined(REXC_NEON_SCAN)
  if constexpr (!Either) {
    // Reduce four independent blocks together on long candidate-free spans.
    // Retain all four masks to recover the first surviving lane.
    auto mask = [&](const std::uint8_t* ptr) {
      return vandq_u8(vceqq_u8(load(ptr), vdupq_n_u8(a)),
                      vceqq_u8(load(ptr + gap), vdupq_n_u8(b)));
    };
    for (; i <= last && last - i >= 63; i += 64) {
      auto ptr = reinterpret_cast<const std::uint8_t*>(s.data() + i);
      auto a0 = mask(ptr), a1 = mask(ptr + 16), a2 = mask(ptr + 32),
           a3 = mask(ptr + 48);
      auto lo = vorrq_u8(a0, a1), hi = vorrq_u8(a2, a3);
      if (vmaxvq_u8(vorrq_u8(lo, hi))) {
        auto lanes = [](uint8x16_t v) {
          return vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0);
        };
        if (auto bits = lanes(a0)) return i + std::countr_zero(bits) / 4;
        if (auto bits = lanes(a1)) return i + 16 + std::countr_zero(bits) / 4;
        if (auto bits = lanes(a2)) return i + 32 + std::countr_zero(bits) / 4;
        return i + 48 + std::countr_zero(lanes(a3)) / 4;
      }
    }
  }
#elif defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
  {
    auto mask = [&](const char* ptr) {
      auto lo = _mm256_cmpeq_epi8(wide(ptr), _mm256_set1_epi8(x));
      auto hi = _mm256_cmpeq_epi8(wide(ptr + gap), _mm256_set1_epi8(y));
      return Either ? _mm256_or_si256(lo, hi) : _mm256_and_si256(lo, hi);
    };
    for (; i <= last && last - i >= 63; i += 64) {
      auto lo = mask(s.data() + i), hi = mask(s.data() + i + 32);
      if (_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) {
        auto bits = unsigned(_mm256_movemask_epi8(lo)) |
                    (std::uint64_t(unsigned(_mm256_movemask_epi8(hi))) << 32);
        return i + std::countr_zero(bits);
      }
    }
  }
  for (; i <= last && last - i >= 31; i += 32) {
    const char* ptr = s.data() + i;
    auto lo = _mm256_cmpeq_epi8(wide(ptr), _mm256_set1_epi8(x));
    auto hi = _mm256_cmpeq_epi8(wide(ptr + gap), _mm256_set1_epi8(y));
    unsigned bits = _mm256_movemask_epi8(Either ? _mm256_or_si256(lo, hi)
                                                : _mm256_and_si256(lo, hi));
    if (bits) return i + std::countr_zero(bits);
  }
#endif
  for (; i <= last && last - i >= 15; i += 16) {
    const char* ptr = s.data() + i;
#ifdef REXC_NEON_SCAN
    auto lo = vceqq_u8(load((const uint8_t*)ptr), vdupq_n_u8(a));
    auto hi = vceqq_u8(load((const uint8_t*)ptr + gap), vdupq_n_u8(b));
    auto mask = Either ? vorrq_u8(lo, hi) : vandq_u8(lo, hi);
    auto bits = vget_lane_u64(
        vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(mask), 4)), 0);
    if (bits) return i + std::countr_zero(bits) / 4;
#elif defined(REXC_WASM_SCAN)
    auto lo = wasm_i8x16_eq(load(ptr), wasm_i8x16_splat(x));
    auto hi = wasm_i8x16_eq(load(ptr + gap), wasm_i8x16_splat(y));
    auto bits = wasm_i8x16_bitmask(Either ? wasm_v128_or(lo, hi)
                                          : wasm_v128_and(lo, hi));
    if (bits) return i + std::countr_zero(bits);
#else
    auto lo = _mm_cmpeq_epi8(load(ptr), _mm_set1_epi8(x));
    auto hi = _mm_cmpeq_epi8(load(ptr + gap), _mm_set1_epi8(y));
    unsigned bits =
        _mm_movemask_epi8(Either ? _mm_or_si128(lo, hi) : _mm_and_si128(lo, hi));
    if (bits) return i + std::countr_zero(bits);
#endif
  }
#endif
  for (; i <= last; ++i)
    if (Either ? (s[i] == x || s[i] == y)
               : (char(s[i] | bit) == x && char(s[i + gap] | bit) == y))
      return i;
  return View::npos;
}

struct Starts {
  int a = -1, b = -1;

  constexpr Starts() = default;

  constexpr explicit Starts(Bits set) {
    for (int k = 0; k < 4; ++k) {
      for (auto w = set.words[k]; w; w &= w - 1) {
        int byte = k * 64 + std::countr_zero(w);
        if (a < 0)
          a = byte;
        else if (b < 0)
          b = byte;
        else {
          a = b = -1;
          return;
        }
      }
    }
  }

  size_t next(View s, size_t i) const {
    if (i >= s.size()) return View::npos;
    return b < 0 ? sparse_byte(s, i, char(a))
                 : scan_pair<true>(s, i, s.size() - 1, a, b);
  }
};

// Three contiguous constraints. The caller bounds the final load by
// the last possible start. Only positive blocks need a lane reduction.
[[gnu::noinline]] inline size_t triple(View s, size_t i, size_t last, int a,
                                       int b, int c) {
#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
  auto mask = [&](const char* p) {
    auto eq = [](const char* q, int x) {
      return _mm256_cmpeq_epi8(
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(q)),
          _mm256_set1_epi8(char(x)));
    };
    return _mm256_and_si256(_mm256_and_si256(eq(p, a), eq(p + 1, b)),
                            eq(p + 2, c));
  };
  for (; i <= last && last - i >= 63; i += 64) {
    auto lo = mask(s.data() + i), hi = mask(s.data() + i + 32);
    if (_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) {
      auto bits = unsigned(_mm256_movemask_epi8(lo)) |
                  (std::uint64_t(unsigned(_mm256_movemask_epi8(hi))) << 32);
      return i + std::countr_zero(bits);
    }
  }
#elif defined(REXC_NEON_SCAN)
  auto mask = [&](const std::uint8_t* p) {
    auto eq = [](const std::uint8_t* q, int x) {
      return vceqq_u8(vld1q_u8(q), vdupq_n_u8(x));
    };
    return vandq_u8(vandq_u8(eq(p, a), eq(p + 1, b)), eq(p + 2, c));
  };
  for (; i <= last && last - i >= 63; i += 64) {
    auto p = reinterpret_cast<const std::uint8_t*>(s.data() + i);
    auto lo = vorrq_u8(mask(p), mask(p + 16));
    auto hi = vorrq_u8(mask(p + 32), mask(p + 48));
    if (vmaxvq_u8(vorrq_u8(lo, hi))) break;
  }
#endif
  // A short tail or positive NEON block can reuse the pair scanner.
  // The caller always verifies the complete literal.
  (void)b;
  return scan_pair<false>(s, i, last, a, c, 2);
}

// Approximate English letter frequency, rarest first. Used only to
// select necessary conditions. It never decides whether a string matches.
constexpr int letter_rank(int c) {
  constexpr View order = "zqxjkvbpgyfwmucldrhsnioate";
  return c >= 'a' && c <= 'z' ? int(order.find(char(c))) : -1;
}

// Keep unconsumed literal candidates from a block in the iterator. Offsets
// belong to the original subject. Discard overlapping hits when advancing past a
// match.
struct LiteralCursor {
  size_t resume = 0;
  std::uint64_t bits = 0;

#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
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
      if (start > last || last - start < 63) return s.find(word, start);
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

  size_t next(View s, size_t start, const char* word) {
#if defined(REXC_NEON_SCAN) || (defined(REXC_SSSE3_SCAN) && defined(__AVX2__))
#ifdef REXC_NEON_SCAN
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
#ifdef REXC_NEON_SCAN
      auto ptr = reinterpret_cast<const std::uint8_t*>(s.data() + start);
      auto eq = [&](int j) {
        return vceqq_u8(vld1q_u8(ptr + j), vdupq_n_u8(word[j]));
      };
      auto matches = vandq_u8(vandq_u8(eq(0), eq(1)), eq(2));
      bits =
          vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(matches), 4)),
              0) &
          0x1111111111111111ULL;
#else
      auto eq = [&](int j) {
        return _mm256_cmpeq_epi8(
            _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(s.data() + start + j)),
            _mm256_set1_epi8(word[j]));
      };
      auto matches = _mm256_and_si256(_mm256_and_si256(eq(0), eq(1)), eq(2));
      bits = unsigned(_mm256_movemask_epi8(matches));
#endif
      resume = start + width;
    }
#endif
    return s.find(View(word, 3), start);
  }
};

struct Filter {
  int byte = -1;
  size_t offset = 0;
  int second = -1;
  size_t gap = 0;
  bool fold = false;
  int middle = -1;
#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
  // Track a short run of the same required range. The final candidate
  // is still checked against the entire expression.
  unsigned char run = 0, run_offset = 0, low = 0, span = 0;

  constexpr void add_range(int lo, int hi, size_t pos, size_t count) {
    if (byte < 0 || hi <= lo || pos > 255 || !count) return;
    if (run && pos == run_offset + size_t(run) && lo == low && hi - lo == span)
      run = std::min<size_t>(8, run + count);
    else if (run < 2) {
      run_offset = pos;
      run = std::min<size_t>(8, count);
      low = lo;
      span = hi - lo;
    }
  }

  // The last two bytes are lookahead for a constraint at offset two.
  // Reduce eight aligned vectors before crossing to scalar registers.
  // Clusters switch back to the paired scan for the rest of the input.
  [[gnu::noinline]] static size_t sparse_pair(View v, char a, char b) {
    constexpr int width = 256;
    auto p = v.data();
    auto n = v.size() - 2;
    size_t i = 0;
    auto k = _mm256_set1_epi8(a);
    while (i < n && (std::uintptr_t(p + i) & 31)) {
      if (p[i] == a && p[i + 2] == b) return i;
      ++i;
    }
    auto eq = [&](size_t j) {
      return _mm256_cmpeq_epi8(
          k, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + i + j)));
    };
    for (; n - i >= width; i += width) {
      auto mask = [&](size_t j) {
        return _mm256_or_si256(_mm256_or_si256(eq(j), eq(j + 32)),
                               _mm256_or_si256(eq(j + 64), eq(j + 96)));
      };
      auto x = mask(0);
      x = _mm256_or_si256(x, mask(128));
      if (_mm256_movemask_epi8(x)) {
        for (int j = 0; j < width; j += 32) {
          unsigned bits = _mm256_movemask_epi8(eq(j));
          if (std::popcount(bits) > 4)
            return scan_pair<false>(v, i + j, n - 1, a, b, 2);
          while (bits) {
            size_t h = i + j + std::countr_zero(bits);
            if (p[h + 2] == b) return h;
            bits &= bits - 1;
          }
        }
      }
    }
    for (; i < n; ++i) {
      i = v.substr(0, n).find(a, i);
      if (i == View::npos || p[i + 2] == b) return i;
    }
    return View::npos;
  }

  size_t ranged(View s, size_t start, size_t last) const {
    auto load = [](const char* p) {
      return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    };
    auto needle = _mm256_set1_epi8(char(byte));
    auto lower = _mm256_set1_epi8(char(low)),
         width = _mm256_set1_epi8(char(span));
    // Overlap the class masks so a run crossing a vector boundary
    // is checked by the next block. At most 31 candidate starts per load.
    unsigned step = 33 - run;
    unsigned valid = (1u << step) - 1;
    for (; last - start >= 32; start += step) {
      auto p = s.data() + start;
      auto candidates = unsigned(_mm256_movemask_epi8(
                            _mm256_cmpeq_epi8(load(p + offset), needle))) &
                        valid;
      if (!candidates) continue;
      auto delta = _mm256_sub_epi8(load(p + run_offset), lower);
      auto ok = _mm256_cmpeq_epi8(_mm256_subs_epu8(delta, width),
                                  _mm256_setzero_si256());
      unsigned bits = _mm256_movemask_epi8(ok);
      for (unsigned j = 0; j < run; ++j) candidates &= bits >> j;
      if (candidates) return start + std::countr_zero(candidates);
    }
    return start;
  }
#else
  constexpr void add_range(int, int, size_t, size_t) {}
#endif

  constexpr void add(int value, size_t pos) {
    if (byte < 0) {
      byte = value;
      offset = pos;
    } else if (value != byte || second < 0) {
      if (pos == offset + 1) middle = value;
      second = value;
      gap = pos - offset;
    }
  }

  constexpr void prefer_rare(View literal) {
    if (literal.size() < 3 || offset || byte < 0 || second < 0 || fold) return;
    // Leave repeated prefixes and the three-byte filter alone unless
    // a rare internal letter provides a more selective constraint.
    if (byte >= 'A' && byte <= 'Z') {
      for (size_t i = 1; i < literal.size(); ++i) {
        int c = static_cast<unsigned char>(literal[i]);
        if (letter_rank(c) >= 0 && letter_rank(c) < letter_rank(second)) {
          gap = i;
          second = c;
        }
      }
    }
    if (literal.size() == 3 && gap == 2 && letter_rank(byte) > 10 &&
        letter_rank(middle) >= 0 && letter_rank(middle) < 4 &&
        letter_rank(second) >= 0 && letter_rank(second) < 4)
      *this = {middle, 1, second, 1};
  }

  constexpr size_t next(View s, size_t start, size_t last) const {
    if (byte < 0 || start > last) return start;
#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
    if (!std::is_constant_evaluated() && run >= 2 && last - start >= 32) {
      // Sparse inputs should pay only for the library byte search.
      // Start the range filter at the first possible window.
      auto pos = s.substr(0, last + offset + 1).find(char(byte), start + offset);
      if (pos == View::npos) return pos;
      start = pos - offset;
      if (last - start < 32) return start;
      start = ranged(s, start, last);
      if (last - start >= 32) return start;
    }
#endif
    if (fold) {
      if (std::is_constant_evaluated()) return start;
      auto hit = scan_pair<false, true>(s, start + offset, last + offset, byte,
                                        second, gap);
      return hit == View::npos ? hit : hit - offset;
    }
    // Two alternatives at one position use OR instead of two constraints.
    if (second >= 0 && !gap) {
      if (std::is_constant_evaluated()) return start;
      auto hit = scan_pair<true>(s, start + offset, last + offset, byte, second);
      return hit == View::npos ? hit : hit - offset;
    }
    if (!std::is_constant_evaluated() && second >= 0 && last - start >= 32) {
#ifdef REXC_NEON_SCAN
      // Check the nearest candidates before setting up a wide scan.
      if (gap == 2 && middle >= 0) {
        auto ptr =
            reinterpret_cast<const std::uint8_t*>(s.data() + start + offset);
        auto x = vceqq_u8(vld1q_u8(ptr), vdupq_n_u8(byte));
        auto y = vceqq_u8(vld1q_u8(ptr + 1), vdupq_n_u8(middle));
        auto z = vceqq_u8(vld1q_u8(ptr + 2), vdupq_n_u8(second));
        auto hits = vandq_u8(vandq_u8(x, y), z);
        auto bits = vget_lane_u64(
            vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hits), 4)), 0);
        if (bits) return start + std::countr_zero(bits) / 4;
        start += 16;
      }
#endif
#ifdef REXC_SSSE3_SCAN
      if (gap == 1 && byte >= 'A' && byte <= 'Z' && second >= 'a' &&
          second <= 'z') {
        auto hit =
            scan_pair<false>(s, start + offset, last + offset, byte, second, 1);
        return hit == View::npos ? hit : hit - offset;
      }
      // On x86 the system memchr is particularly efficient on sparse
      // prefixes. Switch to two streams only for a nearby false hit.
      auto range = s.substr(0, last + offset + 1);
      auto first = range.find(char(byte), start + offset);
      if (first == View::npos) return first;
      if (first - (start + offset) >= 64) {
#if defined(__AVX2__)
        if (gap == 2 && last + offset - first >= 512 &&
            s[first + gap] != char(second)) {
          auto pos = sparse_pair(s.substr(first + 1, last + offset - first + 2),
                                 char(byte), char(second));
          return pos == View::npos ? pos : first + 1 - offset + pos;
        }
#endif
        // Continue single-byte scanning while the initial stays sparse.
        bool close = false;
        while (s[first + gap] != char(second)) {
          auto next = range.find(char(byte), first + 1);
          if (next == View::npos) return next;
          bool nearby = next - first < 16;
          first = next;
          if (nearby && close) break;
          close = nearby;
        }
      }
      if (s[first + gap] == char(second)) return first - offset;
      start = first - offset + 1;
#endif
      auto hit =
          scan_pair<false>(s, start + offset, last + offset, byte, second, gap);
      // Pay for a third stream only after a rejected pair.
      if (gap == 2 && middle >= 0 && hit != View::npos &&
          hit - (start + offset) < 512 && s[hit + 1] != char(middle))
        hit = triple(s, hit + 1, last + offset, byte, middle, second);
      return hit == View::npos ? hit : hit - offset;
    }
    const auto end = last + offset + 1;
    auto hit = s.substr(0, end).find(static_cast<char>(byte), start + offset);
    return hit == View::npos ? hit : hit - offset;
  }
};

constexpr Filter fixed_filter(const auto& p) {
  Filter filter;
  size_t pos = 0;
  for (int pc = p.entry; pc; pc = p.code[pc].b) {
    auto n = p.code[pc];
    if (n.op != Op::byte) continue;
    Interval range(p.sets[n.a]);
    if (range.lo == range.hi)
      filter.add(range.lo, pos);
    else
      filter.add_range(range.lo, range.hi, pos, 1);
    ++pos;
  }
  // No singleton survived (for example an ASCII case-folded literal).
  // A pair of possible starts still rejects most windows without decoding
  // a single instruction. Standalone classes have their own scanner.
  if (filter.byte < 0 && pos > 1) {
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op != Op::byte) continue;
      Starts starts(p.sets[n.a]);
      if (starts.b < 0) break;
      if (starts.a >= 'A' && starts.a <= 'Z' && starts.b == starts.a + 32) {
        size_t i = 1;
        for (int j = n.b; j; j = p.code[j].b) {
          auto t = p.code[j];
          if (t.op != Op::byte) continue;
          Starts pair(p.sets[t.a]);
          // Keep the last constraint until a less frequent letter wins.
          if (pair.a >= 'A' && pair.a <= 'Z' && pair.b == pair.a + 32 &&
              (!filter.fold ||
               letter_rank(pair.b) < letter_rank(filter.second) ||
               letter_rank(filter.second) > 11))
            filter = {starts.b, 0, pair.b, i, true};
          ++i;
        }
        if (filter.fold) return filter;
      }
      return {starts.a, 0, starts.b, 0};
    }
  }
  return filter;
}

// Recognize a required leading byte followed by one repeated ASCII class.
// For each low nibble, encode the accepted high nibbles as an 8-bit mask.
// The upper half of the high-nibble table is zero to reject non-ASCII.
struct ClassRun {
  int head = -1, tail = -1;
  std::uint8_t masks[16]{};
  Starts starts;

  ClassRun() = default;

  constexpr explicit ClassRun(const auto& p) {
    auto first = p.code[p.entry];
    if (first.op != Op::byte) return;
    if (!first.b) {
      // For a standalone class the mask marks rejected bytes, so an
      // all-valid vector can be skipped. Non-ASCII blocks are rechecked.
      tail = first.a;
      starts = Starts(p.sets[tail]);
      for (int i = 0; i < 128; ++i)
        if (!p.sets[tail].has(i)) masks[i & 15] |= 1u << (i >> 4);
      return;
    }
    auto split = p.code[first.b];
    if (split.op != Op::alt || split.b != 0) return;
    auto loop = p.code[split.a];
    if (loop.op != Op::byte || loop.b != first.b) return;
    auto set = p.sets[loop.a];
    if (set.words[2] || set.words[3]) return;
    head = first.a;
    tail = loop.a;
    for (int i = 0; i < 128; ++i)
      if (set.has(i)) masks[i & 15] |= 1u << (i >> 4);
  }

#ifdef REXC_NEON_SCAN
  static constexpr bool simd = true;

  bool vector_test(View s) const {
    const auto* data = reinterpret_cast<const std::uint8_t*>(s.data());
    const auto* end = data + s.size();
    const uint8x16_t bits = {1, 2, 4, 8, 16, 32, 64, 128};
    auto table = vld1q_u8(masks);
    auto valid = [&](uint8x16_t v) {
      auto lo = vandq_u8(v, vdupq_n_u8(15));
      auto hi = vshrq_n_u8(v, 4);
      return vtstq_u8(vqtbl1q_u8(table, lo), vqtbl1q_u8(bits, hi));
    };
    // Overlap the last block to keep every load inside the input.
    if (s.size() < 16) {
      auto v = vcombine_u8(vld1_u8(data), vld1_u8(end - 8));
      return vminvq_u8(valid(v)) != 0;
    }
    while (end - data > 32) {
      if (!vminvq_u8(valid(vld1q_u8(data)))) return false;
      data += 16;
    }
    return vminvq_u8(
               vandq_u8(valid(vld1q_u8(data)), valid(vld1q_u8(end - 16)))) != 0;
  }
#elif defined(REXC_SSSE3_SCAN) || defined(REXC_WASM_SCAN)
  static constexpr bool simd = true;

  template <bool fixed = false>
  bool vector_test(View s) const {
    const auto* data = s.data();
    const auto* end = data + s.size();
    const std::uint8_t bits[16] = {1, 2, 4, 8, 16, 32, 64, 128};
#ifdef REXC_WASM_SCAN
    auto valid = [&](const char* p) {
      auto v = wasm_v128_load(p);
      auto lo = wasm_v128_and(v, wasm_i8x16_splat(15));
      auto hi = wasm_u8x16_shr(v, 4);
      return wasm_i8x16_all_true(
          wasm_v128_and(wasm_i8x16_swizzle(wasm_v128_load(masks), lo),
                        wasm_i8x16_swizzle(wasm_v128_load(bits), hi)));
    };
#else
    auto load = [](const void* p) {
      return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    };
    auto invalid = [&](const char* p) {
      auto v = load(p);
      auto lo = _mm_and_si128(v, _mm_set1_epi8(15));
      auto hi = _mm_and_si128(_mm_srli_epi16(v, 4), _mm_set1_epi8(15));
      auto ok = _mm_and_si128(_mm_shuffle_epi8(load(masks), lo),
                              _mm_shuffle_epi8(load(bits), hi));
      return _mm_cmpeq_epi8(ok, _mm_setzero_si128());
    };
    auto valid = [&](const char* p) { return !_mm_movemask_epi8(invalid(p)); };
    // Check the first and last vectors together for a short run.
    if (fixed && s.size() <= 32)
      return !_mm_movemask_epi8(_mm_or_si128(invalid(data), invalid(end - 16)));
#endif
    while (end - data > 16) {
      if (!valid(data)) return false;
      data += 16;
    }
    return valid(end - 16);
  }
#else
  static constexpr bool simd = false;
#endif
  constexpr size_t locate(const auto& p, View s, size_t start) const {
    if (!std::is_constant_evaluated() && starts.a >= 0)
      return starts.next(s, start);
#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
    if (!std::is_constant_evaluated() && start < s.size() && s.size() >= 32) {
      auto table = _mm256_broadcastsi128_si256(
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(masks)));
      auto bits = _mm256_broadcastsi128_si256(
          _mm_setr_epi8(1, 2, 4, 8, 16, 32, 64, -128, 0, 0, 0, 0, 0, 0, 0, 0));
      auto m = _mm256_set1_epi8(15);
      for (;;) {
        // Overlap the last load and mask off previously consumed lanes.
        auto base = std::min(start, s.size() - 32);
        auto x = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + base));
        auto lo = _mm256_shuffle_epi8(table, _mm256_and_si256(x, m));
        auto hi = _mm256_shuffle_epi8(
            bits, _mm256_and_si256(_mm256_srli_epi16(x, 4), m));
        unsigned candidates = _mm256_movemask_epi8(
            _mm256_cmpeq_epi8(_mm256_and_si256(lo, hi), _mm256_setzero_si256()));
        candidates &= ~0u << (start - base);
        // Non-ASCII lanes also reach this check.
        while (candidates) {
          size_t i = base + std::countr_zero(candidates);
          if (p.sets[tail].has(static_cast<unsigned char>(s[i]))) return i;
          candidates &= candidates - 1;
        }
        start = base + 32;
        if (start == s.size()) return View::npos;
      }
    }
#endif
#ifdef REXC_NEON_SCAN
    // Frozen classes already fold the lookup tables into the short loop.
    if (!std::is_constant_evaluated() &&
        std::is_same_v<std::remove_cvref_t<decltype(p)>, Program>) {
      while (start < s.size() && s.size() - start >= 64) {
        auto ptr = reinterpret_cast<const std::uint8_t*>(s.data() + start);
        auto table = vld1q_u8(masks);
        const uint8x16_t bits = {1, 2, 4, 8, 16, 32, 64, 128};
        auto reject = [&](size_t i) {
          auto v = vld1q_u8(ptr + i);
          return vtstq_u8(vqtbl1q_u8(table, vandq_u8(v, vdupq_n_u8(15))),
                          vqtbl1q_u8(bits, vshrq_n_u8(v, 4)));
        };
        auto lo = vandq_u8(reject(0), reject(16));
        auto hi = vandq_u8(reject(32), reject(48));
        if (!vminvq_u8(vandq_u8(lo, hi))) break;
        start += 64;
      }
    }
#endif
    while (start < s.size()) {
#if defined(REXC_NEON_SCAN) || defined(REXC_WASM_SCAN) || \
    defined(REXC_SSSE3_SCAN)
      if (!std::is_constant_evaluated() && s.size() - start >= 16 &&
          vector_test(s.substr(start, 16))) {
        start += 16;
        continue;
      }
#endif
      auto end = start + std::min<size_t>(16, s.size() - start);
      for (; start < end; ++start)
        if (p.sets[tail].has(static_cast<unsigned char>(s[start]))) return start;
    }
    return View::npos;
  }

  constexpr bool test(const auto& p, View s) const {
    if (s.empty() || !p.sets[head].has(static_cast<unsigned char>(s.front())))
      return false;
    s.remove_prefix(1);
#ifdef REXC_NEON_SCAN
    if (!std::is_constant_evaluated() && s.size() >= 8) return vector_test(s);
#elif defined(REXC_SSSE3_SCAN) || defined(REXC_WASM_SCAN)
    if (!std::is_constant_evaluated() && s.size() >= 16)
      return vector_test<
          !std::is_same_v<std::remove_cvref_t<decltype(p)>, Program> >(s);
#endif
    for (unsigned char c : s)
      if (!p.sets[tail].has(c)) return false;
    return true;
  }
};

// Find a byte in a contiguous starting class. Unsigned subtraction
// wraps bytes below the lower bound past the accepted span.
inline size_t next_in(View s, size_t pos, Interval r) {
  unsigned span = r.hi - r.lo;
  for (; s.size() - pos >= 16; pos += 16) {
#ifdef REXC_NEON_SCAN
    auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + pos));
    auto match = vcleq_u8(vsubq_u8(v, vdupq_n_u8(r.lo)), vdupq_n_u8(span));
    auto mask = vget_lane_u64(
        vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(match), 4)), 0);
    if (mask) return pos + std::countr_zero(mask) / 4;
#elif defined(REXC_SSSE3_SCAN)
    auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + pos));
    auto delta = _mm_sub_epi8(v, _mm_set1_epi8(char(r.lo)));
    auto excess = _mm_subs_epu8(delta, _mm_set1_epi8(char(span)));
    unsigned mask =
        _mm_movemask_epi8(_mm_cmpeq_epi8(excess, _mm_setzero_si128()));
    if (mask) return pos + std::countr_zero(mask);
#elif defined(REXC_WASM_SCAN)
    auto v = wasm_v128_load(s.data() + pos);
    auto delta = wasm_i8x16_sub(v, wasm_i8x16_splat(r.lo));
    unsigned mask =
        wasm_i8x16_bitmask(wasm_u8x16_le(delta, wasm_i8x16_splat(span)));
    if (mask) return pos + std::countr_zero(mask);
#else
    break;
#endif
  }
  for (; pos < s.size(); ++pos)
    if (unsigned(static_cast<unsigned char>(s[pos]) - r.lo) <= span) return pos;
  return View::npos;
}

// Collect literal alternatives in source order. Each byte and each branch
// uses at least one instruction, so their storage is bounded by the program.
struct Alternatives {
  char bytes[limit]{};
  unsigned char lengths[limit]{};
  int count = 0;
  size_t used = 0, longest = 0;
  char suffix = 0;
  bool common = true;
  Bits first_bytes;
  ClassRun rejected;
  // All branches may share a greedy, non-empty trailing class.
  Bits trailing{};
  bool extended = false;

  constexpr bool collect(const auto& p, int pc) {
    auto n = p.code[pc];
    // A backward edge in the lowered graph is a repetition. Following it
    // here could revisit this split without consuming a byte.
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, n.a) && collect(p, n.b);
    auto first = used;
    bool has_tail = false;
    while (pc) {
      n = p.code[pc];
      if (n.op != Op::byte || used == limit) return false;
      auto branch = p.code[n.b];
      if (branch.op == Op::alt && branch.b == 0) {
        auto loop = p.code[branch.a];
        if (loop.op != Op::byte || loop.b != n.b || loop.a != n.a) return false;
        if (count && trailing != p.sets[n.a]) return false;
        trailing = p.sets[n.a];
        has_tail = true;
        common = false;
        break;
      }
      Interval range(p.sets[n.a]);
      if (range.lo != range.hi) return false;
      bytes[used++] = static_cast<char>(range.lo);
      pc = n.b;
    }
    if (used == first || (count && extended != has_tail)) return false;
    extended = has_tail;
    if (count && bytes[used - 1] != suffix) common = false;
    first_bytes.set(static_cast<unsigned char>(bytes[first]));
    suffix = bytes[used - 1];
    lengths[count++] = static_cast<unsigned char>(used - first);
    longest = std::max(longest, used - first);
    return true;
  }

  // Each bit represents one branch, in source order. Intersecting all
  // four tables identifies exact two-byte prefixes, including binary data.
  struct PrefixFilter {
    std::uint8_t low[2][16]{}, high[2][16]{}, offsets[8]{};
    std::uint8_t initial[16]{};
    int base = -1;
    bool ready = false, capitals = false;

    constexpr void build(const Alternatives& a) {
      if (a.count > 8) return;
      capitals = true;
      int offset = 0;
      for (int i = 0; i < a.count; ++i) {
        if (a.lengths[i] < 2) return;
        capitals &= a.bytes[offset] >= 'A' && a.bytes[offset] <= 'Z';
        offsets[i] = offset;
        for (int j = 0; j < 2; ++j) {
          auto b = static_cast<unsigned char>(a.bytes[offset + j]);
          low[j][b & 15] |= 1u << i;
          high[j][b >> 4] |= 1u << i;
        }
        offset += a.lengths[i];
      }
      if (capitals) {
        int first = 255, last = 0;
        for (int i = 0; i < a.count; ++i) {
          int c = a.bytes[offsets[i]];
          first = std::min(first, c);
          last = std::max(last, c);
        }
        if (last - first < 16) {
          base = first;
          for (int i = 0; i < a.count; ++i)
            initial[a.bytes[offsets[i]] - first] |= 1u << i;
        }
      }
      ready = true;
    }

#if defined(REXC_NEON_SCAN) || defined(REXC_SSSE3_SCAN) || \
    defined(REXC_WASM_SCAN)
#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
    static constexpr size_t width = 32;
#else
    static constexpr size_t width = 16;
#endif
    // ASCII capitals have bit 5 clear. Reduce multiple vectors before
    // consulting the prefix tables. False positives only cost a lookup.
    static size_t skip_lower([[maybe_unused]] View text, size_t start) {
#if defined(REXC_NEON_SCAN)
      for (; text.size() - start >= 64; start += 64) {
        auto p = reinterpret_cast<const std::uint8_t*>(text.data() + start);
        auto a = vandq_u8(vld1q_u8(p), vld1q_u8(p + 16));
        auto b = vandq_u8(vld1q_u8(p + 32), vld1q_u8(p + 48));
        if (!vminvq_u8(vandq_u8(vandq_u8(a, b), vdupq_n_u8(32)))) break;
      }
#elif defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
      for (; text.size() - start >= 64; start += 64) {
        auto p = reinterpret_cast<const __m256i*>(text.data() + start);
        auto all =
            _mm256_and_si256(_mm256_loadu_si256(p), _mm256_loadu_si256(p + 1));
        if (!_mm256_testc_si256(all, _mm256_set1_epi8(32))) break;
      }
#endif
      return start;
    }

    // In a narrow band of initials a single ARM table lookup rejects
    // out-of-range bytes. A low-nibble check on the next byte is sufficient
    // for rejection. The ordinary two-byte filter resolves positive blocks.
    size_t skip_pairs([[maybe_unused]] View text, size_t start) const {
#if defined(REXC_NEON_SCAN)
      auto possible = [&](const std::uint8_t* p) {
        auto x = vsubq_u8(vld1q_u8(p), vdupq_n_u8(base));
        auto y = vandq_u8(vld1q_u8(p + 1), vdupq_n_u8(15));
        return vandq_u8(vqtbl1q_u8(vld1q_u8(initial), x),
                        vqtbl1q_u8(vld1q_u8(low[1]), y));
      };
      for (; text.size() - start > 32; start += 32) {
        auto p = reinterpret_cast<const std::uint8_t*>(text.data() + start);
        if (vmaxvq_u8(vorrq_u8(possible(p), possible(p + 16)))) break;
      }
#elif defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
      auto table = [](const std::uint8_t* t) {
        return _mm256_broadcastsi128_si256(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(t)));
      };
      auto possible = [&](const char* p) {
        auto x = _mm256_sub_epi8(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)),
            _mm256_set1_epi8(char(base)));
        // Saturate indices >= 16 into the high-bit-set (zero) region.
        x = _mm256_adds_epu8(x, _mm256_set1_epi8(112));
        auto y = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + 1));
        return _mm256_and_si256(
            _mm256_shuffle_epi8(table(initial), x),
            _mm256_shuffle_epi8(table(low[1]),
                                _mm256_and_si256(y, _mm256_set1_epi8(15))));
      };
      for (; text.size() - start > 64; start += 64) {
        auto p = text.data() + start;
        auto hits = _mm256_or_si256(possible(p), possible(p + 32));
        if (!_mm256_testz_si256(hits, hits)) break;
      }
#endif
      return start;
    }

    // Both loads are in bounds when there are at least width + 1 bytes.
    auto candidates(const char* p, std::uint8_t* bits) const {
#ifdef REXC_NEON_SCAN
      auto lookup = [&](int j) {
        auto x = vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + j));
        auto l = vqtbl1q_u8(vld1q_u8(low[j]), vandq_u8(x, vdupq_n_u8(15)));
        auto h = vqtbl1q_u8(vld1q_u8(high[j]), vshrq_n_u8(x, 4));
        return vandq_u8(l, h);
      };
      auto hits = vandq_u8(lookup(0), lookup(1));
      auto empty = vceqq_u8(hits, vdupq_n_u8(0));
      auto mask =
          ~vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(empty), 4)),
              0) &
          0x1111111111111111ULL;
      if (mask) vst1q_u8(bits, hits);
#elif defined(REXC_WASM_SCAN)
      auto lookup = [&](int j) {
        auto x = wasm_v128_load(p + j);
        auto l = wasm_i8x16_swizzle(wasm_v128_load(low[j]),
                                    wasm_v128_and(x, wasm_i8x16_splat(15)));
        auto h =
            wasm_i8x16_swizzle(wasm_v128_load(high[j]), wasm_u8x16_shr(x, 4));
        return wasm_v128_and(l, h);
      };
      auto hits = wasm_v128_and(lookup(0), lookup(1));
      unsigned mask =
          wasm_i8x16_bitmask(wasm_i8x16_ne(hits, wasm_i8x16_splat(0)));
      if (mask) wasm_v128_store(bits, hits);
#elif defined(__AVX2__)
      auto table = [](const std::uint8_t* t) {
        return _mm256_broadcastsi128_si256(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(t)));
      };
      auto lookup = [&](int j) {
        auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + j));
        auto m = _mm256_set1_epi8(15);
        auto l = _mm256_shuffle_epi8(table(low[j]), _mm256_and_si256(x, m));
        auto h = _mm256_shuffle_epi8(
            table(high[j]), _mm256_and_si256(_mm256_srli_epi16(x, 4), m));
        return _mm256_and_si256(l, h);
      };
      auto hits = _mm256_and_si256(lookup(0), lookup(1));
      unsigned mask = ~unsigned(
          _mm256_movemask_epi8(_mm256_cmpeq_epi8(hits, _mm256_setzero_si256())));
      if (mask) _mm256_storeu_si256(reinterpret_cast<__m256i*>(bits), hits);
#else
      auto lookup = [&](int j) {
        auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j));
        auto m = _mm_set1_epi8(15);
        auto l = _mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(low[j])),
            _mm_and_si128(x, m));
        auto h = _mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(high[j])),
            _mm_and_si128(_mm_srli_epi16(x, 4), m));
        return _mm_and_si128(l, h);
      };
      auto hits = _mm_and_si128(lookup(0), lookup(1));
      unsigned mask =
          0xffffu ^
          unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(hits, _mm_setzero_si128())));
      if (mask) _mm_storeu_si128(reinterpret_cast<__m128i*>(bits), hits);
#endif
      return mask;
    }
#endif
  } filter;

  constexpr View verify(View s, int i, size_t offset) const {
    View token(bytes + offset, lengths[i]);
    if (!s.starts_with(token)) return {};
    auto end = token.size();
    if (extended) {
      while (end < s.size() && trailing.has(static_cast<unsigned char>(s[end])))
        ++end;
      if (end == token.size()) return {};
    }
    return s.substr(0, end);
  }

  constexpr View verify_all(View s) const {
    size_t offset = 0;
    for (int i = 0; i < count; ++i) {
      if (auto hit = verify(s, i, offset); !hit.empty()) return hit;
      offset += lengths[i];
    }
    return {};
  }

  Starts starts;
  Alternatives() = default;

  constexpr explicit Alternatives(const auto& p) {
    if (p.names.size() != 1 || p.code[p.entry].op != Op::alt ||
        !collect(p, p.entry))
      count = 0;
    if (count && !common) {
      starts = Starts(first_bytes);
      // A single common initial or just two branches need no tables.
      if (starts.b >= 0 && count > 2) starts = Starts{};
      if (starts.a < 0) filter.build(*this);
      for (int i = 0; i < 128; ++i)
        if (!first_bytes.has(i)) rejected.masks[i & 15] |= 1u << (i >> 4);
    }
  }

  // If no suffix is shared, skip entire blocks with no possible first
  // byte. Test candidates in source order to preserve leftmost priority.
  constexpr View by_first(View text, size_t start) const {
    while (start < text.size()) {
#if defined(REXC_NEON_SCAN) || defined(REXC_WASM_SCAN) || \
    defined(REXC_SSSE3_SCAN)
      if (!std::is_constant_evaluated() && text.size() - start >= 32 &&
          rejected.vector_test(text.substr(start, 32))) {
        start += 32;
        continue;
      }
#endif
      auto last = start + std::min<size_t>(32, text.size() - start);
      for (; start < last; ++start) {
        if (!first_bytes.has(static_cast<unsigned char>(text[start]))) continue;
        if (auto hit = verify_all(text.substr(start)); !hit.empty()) return hit;
      }
    }
    return {};
  }

#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
  // Compare both two-byte prefixes on even and odd starts. The shifted
  // load needs one more byte than the block of possible start positions.
  View two_prefixes(View text, size_t start) const {
    auto word = [](const char* p) {
      return _mm256_set1_epi16(
          short((unsigned char)p[0] | (unsigned char)p[1] << 8));
    };
    auto a = word(bytes), b = word(bytes + lengths[0]);
    auto candidates = [&](const char* p) {
      auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      return _mm256_or_si256(_mm256_cmpeq_epi16(x, a), _mm256_cmpeq_epi16(x, b));
    };
    for (; text.size() - start > 64; start += 64) {
      auto p = text.data() + start;
      auto e0 = candidates(p), o0 = candidates(p + 1), e1 = candidates(p + 32),
           o1 = candidates(p + 33);
      if (!_mm256_movemask_epi8(
              _mm256_or_si256(_mm256_or_si256(e0, o0), _mm256_or_si256(e1, o1))))
        continue;
      auto lanes = [](__m256i e, __m256i o) {
        return unsigned(_mm256_movemask_epi8(
            _mm256_blendv_epi8(e, o, _mm256_set1_epi16(-256))));
      };
      auto mask = lanes(e0, o0) | (std::uint64_t(lanes(e1, o1)) << 32);
      while (mask) {
        auto pos = start + std::countr_zero(mask);
        int rank = text[pos] != bytes[0];
        auto hit = verify(text.substr(pos), rank, rank ? lengths[0] : 0);
        if (!hit.empty()) return hit;
        mask &= mask - 1;
      }
    }
    return by_first(text, start);
  }
#endif

  constexpr View search(View text, size_t start) const {
    if (!common) {
      if (start >= text.size()) return {};
      if (!std::is_constant_evaluated() && starts.a >= 0) {
#if defined(REXC_SSSE3_SCAN) && defined(__AVX2__)
        if (starts.b >= 0 && lengths[0] >= 2 && lengths[1] >= 2 &&
            text.size() - start > 64)
          return two_prefixes(text, start);
#endif
        for (auto pos = starts.next(text, start); pos != View::npos;
             pos = starts.next(text, pos + 1)) {
          // With exactly two distinct initials only one branch can win.
          if (starts.b >= 0) {
            int rank = text[pos] != bytes[0];
            auto hit = verify(text.substr(pos), rank, rank ? lengths[0] : 0);
            if (!hit.empty()) return hit;
          } else if (auto hit = verify_all(text.substr(pos)); !hit.empty())
            return hit;
        }
        return {};
      }
#if defined(REXC_NEON_SCAN) || defined(REXC_SSSE3_SCAN) || \
    defined(REXC_WASM_SCAN)
      if (!std::is_constant_evaluated() && filter.ready) {
        constexpr auto width = PrefixFilter::width;
        if (filter.capitals) start = filter.skip_lower(text, start);
        for (; text.size() - start > width; start += width) {
          if (filter.base >= 0) {
            start = filter.skip_pairs(text, start);
            if (text.size() - start <= width) break;
          }
          std::uint8_t bits[width]{};
          auto mask = filter.candidates(text.data() + start, bits);
          while (mask) {
            auto lane = std::countr_zero(mask);
#ifdef REXC_NEON_SCAN
            lane /= 4;
#endif
            for (unsigned branches = bits[lane]; branches;
                 branches &= branches - 1) {
              auto i = std::countr_zero(branches);
              if (auto hit =
                      verify(text.substr(start + lane), i, filter.offsets[i]);
                  !hit.empty())
                return hit;
            }
            mask &= mask - 1;
          }
        }
      }
#endif
      return by_first(text, start);
    }
    size_t best = View::npos, length = 0;
    int rank = count;
    for (size_t end = text.find(suffix, start); end != View::npos;
         end = text.find(suffix, end + 1)) {
      // A later suffix can still belong to an earlier, longer alternative.
      if (best != View::npos && end + 1 - best > longest) break;
      size_t offset = 0;
      for (int i = 0; i < count; ++i) {
        size_t len = lengths[i];
        View word(bytes + offset, len);
        offset += len;
        if (len > end + 1 - start) continue;
        size_t pos = end + 1 - len;
        if ((pos < best || (pos == best && i < rank)) &&
            text.substr(pos, len) == word) {
          best = pos;
          length = len;
          rank = i;
        }
      }
      if (best == start && rank == 0) break;
      if (best != View::npos && text.size() - best > longest)
        text = text.substr(0, best + longest);
    }
    return best == View::npos ? View{} : text.substr(best, length);
  }
};

}  // namespace rexc::detail

#undef REXC_NEON_SCAN
#undef REXC_WASM_SCAN
#undef REXC_SSSE3_SCAN

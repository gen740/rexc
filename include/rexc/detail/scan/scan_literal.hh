#pragma once
#include "../base/util.hh"
#include "scan.hh"

namespace rexc::detail {

// Approximate English letter frequency, rarest first. Used only to
// select necessary conditions. It never decides whether a string matches.
alignas(32) inline constexpr auto letter_ranks = [] {
  constexpr View order = "zqxjkvbpgyfwmucldrhsnioate";
  base::Array<unsigned char, 26> ranks{};
  for (unsigned i = 0; i < order.size(); ++i) ranks[order[i] - 'a'] = i;
  return ranks;
}();

constexpr int letter_rank(int c) {
  return c >= 'a' && c <= 'z' ? int(letter_ranks[c - 'a']) : -1;
}

// A prefix of period two and at least seven bytes contains an aligned
// four-byte word in one of two rotations for every possible start.
// Probe four starts per lane and verify surviving blocks in input order.
inline size_t periodic_prefix(View s, size_t start, size_t last, View needle) {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
#ifdef REXC_DETAIL_AVX2
  // Align the vector loads for long scans. Check the omitted starts
  // with the first pair, including candidates at the seam.
  if (last - start >= 256) {
    auto misalignment = reinterpret_cast<uintptr_t>(s.data() + start + 3) & 31;
    auto stop = start + ((32 - misalignment) & 31);
    for (; start < stop; ++start)
      if (s[start] == needle[0] && s[start + 1] == needle[1]) return start;
  }
#endif
  uint32_t a, b;
  __builtin_memcpy(&a, needle.data(), 4);
  __builtin_memcpy(&b, needle.data() + 1, 4);
#ifdef REXC_DETAIL_AVX2
  // Both rotations agree on every bit selected by the invariant mask.
  // Test four vectors before reducing. Exact verification follows.
  if (base::popcount(a ^ b) <= 16) {
    auto invariant = _mm256_set1_epi32(int(~(a ^ b)));
    auto want = _mm256_set1_epi32(int(a & b));
    auto candidate = [&](const char* p) {
      auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      return _mm256_cmpeq_epi32(_mm256_and_si256(x, invariant), want);
    };
    while (last - start >= 127) {
      auto p = s.data() + start + 3;
      auto x = _mm256_or_si256(candidate(p), candidate(p + 32));
      auto y = _mm256_or_si256(candidate(p + 64), candidate(p + 96));
      if (_mm256_movemask_epi8(_mm256_or_si256(x, y))) break;
      if (last - start == 127) return View::npos;
      start += 128;
    }
  }
#endif
  for (; last - start >= 63; start += 64) {
    auto p = s.data() + start + 3;
#ifdef REXC_DETAIL_AVX2
    auto either = [&](const char* q) {
      auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(q));
      return _mm256_or_si256(_mm256_cmpeq_epi32(x, _mm256_set1_epi32(a)),
                             _mm256_cmpeq_epi32(x, _mm256_set1_epi32(b)));
    };
    if (_mm256_movemask_epi8(_mm256_or_si256(either(p), either(p + 32)))) break;
#else
    auto either = [&](const char* q) {
      auto x =
          vreinterpretq_u32_u8(vld1q_u8(reinterpret_cast<const uint8_t*>(q)));
      return vorrq_u32(vceqq_u32(x, vdupq_n_u32(a)),
                       vceqq_u32(x, vdupq_n_u32(b)));
    };
    if (vmaxvq_u32(vorrq_u32(vorrq_u32(either(p), either(p + 16)),
                             vorrq_u32(either(p + 32), either(p + 48)))))
      break;
#endif
    if (last - start == 63) return View::npos;
  }
#else
  (void)s;
  (void)last;
  (void)needle;
#endif
  return start;
}

struct Filter {
  int byte = -1;
  size_t offset = 0;
  int second = -1;
  size_t gap = 0;
  bool fold = false;
  int middle = -1;
#if defined(REXC_DETAIL_AVX2)
  // Track a short run of the same required range. The final candidate
  // is still checked against the entire expression.
  unsigned char run = 0, run_offset = 0, low = 0, span = 0;

  constexpr void add_range(int lo, int hi, size_t pos, size_t count) {
    if (byte < 0 || hi <= lo || pos > 255 || !count) return;
    if (run && pos == run_offset + size_t(run) && lo == low && hi - lo == span)
      run = base::min<size_t>(8, run + count);
    else if (run < 2) {
      run_offset = pos;
      run = base::min<size_t>(8, count);
      low = lo;
      span = hi - lo;
    }
  }

  // The last Gap bytes are lookahead for the second constraint.
  // Gap zero searches for a single byte (a == b).
  // Reduce eight aligned vectors before crossing to scalar registers.
  // Clusters switch back to the paired scan for the rest of the input.
  template <size_t Gap = 2>
  [[gnu::noinline]] static size_t sparse_pair(View v, char a, char b) {
    constexpr int width = 256;
    auto p = v.data();
    auto n = v.size() - Gap;
    size_t i = 0;
    auto k = _mm256_set1_epi8(a);
    while (i < n && (uintptr_t(p + i) & 31)) {
      if (p[i] == a && p[i + Gap] == b) return i;
      ++i;
    }
    auto eq = [&](size_t j) {
      return _mm256_cmpeq_epi8(
          k, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + i + j)));
    };
    for (; n - i >= width; i += width) {
      // The sparse loop can outrun the hardware stream prefetcher at
      // page crossings. Touch only in-range addresses, one per block.
      if (n - i > 4096) _mm_prefetch(p + i + 4096, _MM_HINT_T0);
      auto reduce = [](__m256i w, __m256i x, __m256i y, __m256i z) {
        return _mm256_or_si256(_mm256_or_si256(w, x), _mm256_or_si256(y, z));
      };
      auto v0 = eq(0), v1 = eq(32), v2 = eq(64), v3 = eq(96);
      auto v4 = eq(128), v5 = eq(160), v6 = eq(192), v7 = eq(224);
      auto lo = reduce(v0, v1, v2, v3);
      auto hi = reduce(v4, v5, v6, v7);
      if (!_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) continue;
      if constexpr (!Gap) break;
      // Sample one vector for density. The combined mask can make
      // scattered hits in a sparse block look like a cluster.
      if (base::popcount(unsigned(_mm256_movemask_epi8(v0))) > 4) break;
      // Only a surviving block needs the shifted loads. The Gap bytes
      // reserved above cover the last load.
      auto pair = [&](int j, __m256i first) {
        auto q = reinterpret_cast<const __m256i*>(p + i + j + Gap);
        auto second =
            _mm256_cmpeq_epi8(_mm256_loadu_si256(q), _mm256_set1_epi8(b));
        return _mm256_and_si256(first, second);
      };
      auto left = reduce(pair(0, v0), pair(32, v1), pair(64, v2), pair(96, v3));
      auto right =
          reduce(pair(128, v4), pair(160, v5), pair(192, v6), pair(224, v7));
      if (_mm256_movemask_epi8(_mm256_or_si256(left, right))) break;
    }
    // The reduction loses block order. Resolve the first hit and any
    // partial final block in forward order.
    if constexpr (Gap)
      return i < n ? scan_pair<false>(v, i, n - 1, a, b, Gap) : View::npos;
    return v.find(a, i);
  }

  static size_t sparse_single(View s, size_t start, char byte) {
    if (s.size() - start < 4096) return s.find(byte, start);
    auto pos = sparse_pair<0>(s.substr(start), byte, byte);
    return pos == View::npos ? pos : start + pos;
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
      if (candidates) return start + base::countr_zero(candidates);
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
    // For UTF-8 literals a leading byte often identifies only a script.
    // Use the trailing byte of the first scalar and the final byte instead.
    if (byte >= 194 && byte <= 244 && (second & 192) == 128) {
#ifdef REXC_DETAIL_NEON
      // A shorter scalar embedded in a sequence of three-byte characters
      // is often a better discriminator than either end of the literal.
      if (byte >= 224 && literal.size() >= 16) {
        for (size_t i = 3; i + 1 < literal.size(); ++i) {
          auto c = static_cast<unsigned char>(literal[i]);
          if (c >= 194 && c < 224) {
            *this = {int(c), i, int(static_cast<unsigned char>(literal[i + 1])),
                     1};
            return;
          }
        }
      }
#endif
      size_t end = byte < 224 ? 1 : byte < 240 ? 2 : 3;
      if (end + 1 < literal.size() && (literal[end] & 192) == 128) {
        *this = {int(static_cast<unsigned char>(literal[end])), end,
                 int(static_cast<unsigned char>(literal.back())),
                 literal.size() - 1 - end};
        return;
      }
    }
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
#if defined(REXC_DETAIL_AVX2)
    if (!__builtin_is_constant_evaluated() && run >= 2 && last - start >= 32) {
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
      if (__builtin_is_constant_evaluated()) return start;
      auto hit = scan_pair<false, true>(s, start + offset, last + offset, byte,
                                        second, gap);
      return hit == View::npos ? hit : hit - offset;
    }
    // Two alternatives at one position use OR instead of two constraints.
    if (second >= 0 && !gap) {
      if (__builtin_is_constant_evaluated()) return start;
      auto hit = scan_pair<true>(s, start + offset, last + offset, byte, second);
      return hit == View::npos ? hit : hit - offset;
    }
    if (!__builtin_is_constant_evaluated() && second >= 0 &&
        last - start >= 32) {
#ifdef REXC_DETAIL_NEON
      // Check the nearest candidates before setting up a wide scan.
      if (gap == 2 && middle >= 0) {
        auto ptr = reinterpret_cast<const uint8_t*>(s.data() + start + offset);
        auto x = vceqq_u8(vld1q_u8(ptr), vdupq_n_u8(byte));
        auto y = vceqq_u8(vld1q_u8(ptr + 1), vdupq_n_u8(middle));
        auto z = vceqq_u8(vld1q_u8(ptr + 2), vdupq_n_u8(second));
        auto hits = vandq_u8(vandq_u8(x, y), z);
        auto bits = vget_lane_u64(
            vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hits), 4)), 0);
        if (bits) return start + base::countr_zero(bits) / 4;
        start += 16;
      }
#endif
#ifdef REXC_DETAIL_SSSE3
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
#if defined(REXC_DETAIL_AVX2)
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
      // The scalar probe must enforce the same adjacent byte as the
      // vector path, or dense false pairs repeatedly enter the verifier.
      if (s[first + gap] == char(second) &&
          (gap <= 2 || middle < 0 || s[first + 1] == char(middle)))
        return first - offset;
      start = first - offset + 1;
#endif
      auto hit =
          scan_pair<false>(s, start + offset, last + offset, byte, second, gap);
      // Keep the far pair for isolated misses. If two nearby pairs
      // fail on the same byte, skip to its next occurrence before
      // resuming the original pair search.
      while (gap > 2 && middle >= 0 && hit != View::npos &&
             s[hit + 1] != char(middle)) {
        auto prior = hit;
        hit = scan_pair<false>(s, hit + 1, last + offset, byte, second, gap);
        if (hit != View::npos && hit - prior < 32 &&
            s[hit + 1] != char(middle)) {
          auto rest = s.substr(1, last + offset + 1);
          auto next = sparse_byte(rest, hit + 1, char(middle));
          if (next == View::npos) return next;
          hit = scan_pair<false>(s, next, last + offset, byte, second, gap);
        }
      }
      // Pay for a third stream only after a rejected pair.
      if (gap == 2 && middle >= 0 && hit != View::npos &&
          hit - (start + offset) < 512 && s[hit + 1] != char(middle)) {
        // The middle byte just rejected an outer pair. A sparse middle
        // can reject the whole remaining block with a single stream.
        auto i = hit + 1;
        if (last + offset - hit >= 512) {
          i = sparse_byte(s.substr(1, last + offset + 1), i, char(middle));
          if (i == View::npos) return i;
        }
        hit = triple(s, i, last + offset, byte, middle, second);
      }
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
  // Prefer two folded letters to a common pair of delimiters. A single
  // folded predicate still needs the exact singleton when one exists.
  if (pos > 1 &&
      (filter.second < 0 || (!word(filter.byte) && !word(filter.second)))) {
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
      if (filter.byte >= 0) return filter;
      return {starts.a, 0, starts.b, 0};
    }
  }
  return filter;
}

}  // namespace rexc::detail

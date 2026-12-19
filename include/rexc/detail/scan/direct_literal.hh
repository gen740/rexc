#pragma once
#include "../engine/direct.hh"
#include "../engine/run.hh"
#include "scan_alternatives.hh"
#include "scan_cursor.hh"
#include "word_runs.hh"

namespace rexc::detail {

// Direct literals share their byte storage with the context and folded
// triple scanners. Only a plain, unanchored literal needs the full search.
struct DirectLiteral {
  char bytes[Direct::capacity]{};
  bool periodic = false;
#ifdef REXC_DETAIL_AVX2
  int prefix_band = -1;

  // If the first 25 bytes share their high three bits, every match
  // starting in [i,i+55] must intersect [i+24,i+55] in that band.
  // Stop at the first possible block and let the usual filter verify it.
  static size_t skip_bands(View s, size_t i, size_t last, int band) {
    auto mask = _mm256_set1_epi8(char(0xe0)),
         want = _mm256_set1_epi8(char(band));
    for (; last - i >= 224; i += 224) {
      auto eq = [&](size_t offset) {
        auto v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + i + 24 + offset));
        return _mm256_cmpeq_epi8(_mm256_and_si256(v, mask), want);
      };
      auto block = _mm256_or_si256(_mm256_or_si256(eq(0), eq(56)),
                                   _mm256_or_si256(eq(112), eq(168)));
      if (_mm256_movemask_epi8(block)) break;
    }
    return i;
  }
#endif

#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
  // X+ Y+ literal optionally followed by Y+ X+. Each boundary is
  // determined by disjoint classes. A rejected suffix cannot hide a
  // later match, so resume at the next literal, including overlaps.
  size_t word_size = 0;
  bool trailing = false, word_prefix = false;

  bool build_context(const Program& program, const Sequence& sequence,
                     unsigned char* classes) {
    auto c = sequence.candidate;
    if (!sequence.valid || program.names.size() != 1 || c.second < 0 ||
        c.byte < 0)
      return false;
    int second = Candidate::plus(program, program.entry);
    int pc = Candidate::plus(program, second);
    size_t n = 0;
    while (pc && Candidate::plus(program, pc) < 0) {
      auto inst = program.code[pc];
      if (inst.op != Op::byte || n >= sizeof(bytes)) return false;
      Interval r(program.sets[inst.a]);
      if (r.lo != r.hi) return false;
      bytes[n++] = char(r.lo);
      pc = inst.b;
    }
    if (n < 2) return false;
    if (pc) {
      if (program.code[pc].a != c.second) return false;
      pc = Candidate::plus(program, pc);
      if (!pc || program.code[pc].a != c.first ||
          Candidate::plus(program, pc) != 0)
        return false;
      trailing = true;
    }
    for (int i = 0; i < 256; ++i)
      classes[i] =
          program.sets[c.first].has(i) | (program.sets[c.second].has(i) << 1);
    // The two field classes are disjoint by construction.
    word_prefix =
        program.sets[c.first] == word_bytes &&
        Candidate::disjoint(program.sets[c.first], program.sets[c.second]);
    word_size = n;
    return true;
  }

  Capture context(View s, size_t start, [[maybe_unused]] LiteralCursor& cursor,
                  const unsigned char* classes) const {
    View word(bytes, word_size);
    auto type = [&](size_t i) {
      return classes[static_cast<unsigned char>(s[i])];
    };
    size_t scan = start;
    while (s.size() - scan >= word_size + 2) {
#ifdef REXC_DETAIL_AVX2
      auto pos = cursor.pair(s, scan + 2, word, word_size - 1);
#else
      auto pos = scan_pair<false>(s, scan + 2, s.size() - word_size,
                                  word.front(), word.back(), word_size - 1);
      if (pos != View::npos && s.substr(pos, word_size) != word) {
        scan = pos - 1;
        continue;
      }
#endif
      if (pos == View::npos) break;
      scan = pos - 1;
      size_t first = pos, end = pos + word_size;
      if (type(first - 1) != 2) continue;
      do {
        --first;
      } while (first > start && type(first - 1) == 2);
      if (first == start || type(first - 1) != 1) continue;
      if (word_prefix) {
        while (first - start >= 32) {
          auto bits = WordRuns::mask(s.data() + first - 32);
          first -= std::countl_one(bits);
          if (bits != ~0u) break;
        }
      }
      while (first > start && type(first - 1) == 1) --first;
      if (trailing) {
        if (end == s.size() || type(end) != 2) continue;
        do {
          ++end;
        } while (end < s.size() && type(end) == 2);
        if (end == s.size() || type(end) != 1) continue;
        do {
          ++end;
        } while (end < s.size() && type(end) == 1);
      }
      return s.substr(first, end - first);
    }
    return {};
  }
#endif

  ScanKind prepare(const Direct& direct, Filter& filter, size_t slots) {
    if (!direct.length || direct.begin || direct.end || direct.run || slots != 1)
      return ScanKind::general;
    for (size_t i = 0; i < direct.length; ++i) {
      auto r = direct.ranges[i];
      if (r.lo != r.hi) return ScanKind::general;
      bytes[i] = char(r.lo);
    }
    auto kind = ScanKind::plain;
    filter.prefer_rare(View(bytes, direct.length));
    periodic = direct.length >= 7 && bytes[0] != bytes[1] &&
               std::equal(bytes, bytes + 5, bytes + 2);
#if defined(REXC_DETAIL_AVX2)
    if (direct.length >= 25 && std::all_of(bytes + 1, bytes + 25, [&](char c) {
          return ((c ^ bytes[0]) & 0xe0) == 0;
        }))
      prefix_band = bytes[0] & 0xe0;
    if (direct.length >= 3 && bytes[0] >= 'A' && bytes[0] <= 'Z' &&
        bytes[1] >= 'a' && bytes[1] <= 'z' && filter.gap && !filter.offset) {
      kind = ScanKind::pair;
    }
#endif
    if (direct.length == 3 && bytes[0] >= 'a' && bytes[0] <= 'z')
      kind = ScanKind::triple;
#if defined(REXC_DETAIL_NEON)
    if (kind == ScanKind::triple && letter_rank(bytes[0]) >= 20 &&
        letter_rank(bytes[1]) >= 20 && letter_rank(bytes[2]) >= 20)
      kind = ScanKind::frequent_triple;
#endif
    return kind;
  }

  // Short, plain literals can skip the long-input filter selection.
  // The singleton probe has already checked the remaining width.
  Capture search_short(View s, size_t start, size_t n,
                       const Filter& filter) const {
#ifdef REXC_DETAIL_NEON
    if (n >= 16) return short_tail(s, start, n);
#endif
    return search(s, start, n, filter, false);
  }

  Capture search(View s, size_t start, size_t n, const Filter& filter,
                 [[maybe_unused]] bool frequent_triple) const {
    // Short-range probes can arrive here with an empty subject. Prove
    // there is a full candidate before reading even its first byte.
    if (start >= s.size() || n > s.size() - start) return {};
    const char* literal = bytes;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
    // In a short tail, a dense leading byte can cause one comparison
    // per lane. Test the opposite end before comparing the whole literal.
    constexpr size_t lanes = Alternatives::PrefixFilter::width;
    if (n > 1 && n < 16 && s.size() - start <= 2 * lanes &&
        s[start] == literal[0]) {
      const auto last = s.size() - n;
      for (; start <= last; ++start) {
        if (s[start + n - 1] == literal[n - 1] &&
            s.substr(start, n) == View(literal, n))
          return s.substr(start, n);
      }
      return {};
    }
#endif
#if defined(REXC_DETAIL_AVX2)
    if (s.size() - start <= 64 && s.size() - start >= 32 && n <= 32) {
      return short_window(s, start, n);
    }
#endif
    if (n == 1) {
      return single_byte(s, start);
    }
    auto last = s.size() - n;
    View needle(literal, n);
    if (periodic && last - start >= 63 && literal[0] >= 'A' &&
        literal[0] <= 'Z') {
      // Continue with a single byte while probes are sparse. Dense
      // candidates switch to the periodic filter at the first untested start.
      size_t probes = 0, origin = start;
      while (start <= last) {
        size_t at;
#ifdef REXC_DETAIL_AVX2
        // Once the initial proves sparse, check the following byte
        // without returning from the aligned block scan on each hit.
        if (probes && last - start >= 512 && (start - origin) / 512 >= probes) {
          auto hit = Filter::sparse_pair<1>(s.substr(start, last - start + 2),
                                            literal[0], literal[1]);
          if (hit == View::npos) return {};
          at = start + hit;
        } else
#endif
          at = sparse_byte(s.substr(0, last + 1), start, literal[0]);
        if (at == View::npos) return {};
        if (s[at + 1] == literal[1] && s.substr(at, n) == needle)
          return s.substr(at, n);
        start = at + 1;
        if (++probes > 8 + (start - origin) / 512) break;
      }
      if (start > last) return {};
    }
    if (periodic && last - start >= 63) {
      start = periodic_prefix(s, start, last, needle);
      if (start == View::npos) return {};
    }
#ifdef REXC_DETAIL_AVX2
    // Three- and four-byte scalar leads benefit from a selective interior
    // pair. Two-byte leads keep the existing byte-band skip.
    if (n > 8 && static_cast<unsigned char>(literal[0]) >= 224 &&
        filter.offset && filter.gap && last - start >= 64) {
      for (; start <= last; ++start) {
        auto i = scan_pair<false>(s, start + filter.offset, last + filter.offset,
                                  filter.byte, filter.second, filter.gap);
        if (i == View::npos) break;
        start = i - filter.offset;
        if (s.substr(start, n) == needle) return s.substr(start, n);
      }
      return {};
    }
    if (prefix_band >= 0 && last - start >= 4096)
      start = skip_bands(s, start, last, prefix_band);
#endif
#if defined(REXC_DETAIL_NEON)
    if (n >= 16 && last - start <= 48) return short_tail(s, start, n);
    if (n >= 16 && last - start >= 128) {
      // Preserve subject alignment unless the needle begins with a run.
      // In that case the final byte can reject the entire run in one scan.
      size_t probe = literal[0] == literal[1] ? n - 1 : 0;
      start = sparse_byte(s.substr(probe, last + 1), start, literal[probe]);
      if (start == View::npos) return {};
      if (equal_long(s.data() + start, n)) return s.substr(start, n);
      ++start;
    }
    // For common three-letter words use both alignments of the first
    // halfword. The outer pair alone admits too many false positives.
    if (frequent_triple && last - start >= 64) {
      // Check adjacent pairs at even and odd starts. Only load the
      // third stream when one of the two-byte predicates survives.
      auto pair =
          vdupq_n_u16(unsigned(literal[0]) | (unsigned(literal[1]) << 8));
      auto test = [&](const std::uint8_t* ptr) {
        return vceqq_u16(vreinterpretq_u16_u8(vld1q_u8(ptr)), pair);
      };
      for (; last - start >= 63; start += 64) {
        auto p = reinterpret_cast<const std::uint8_t*>(s.data() + start);
        auto mask = [&](size_t i) {
          return vorrq_u16(test(p + i), test(p + i + 1));
        };
        auto lo = vorrq_u16(mask(0), mask(16)),
             hi = vorrq_u16(mask(32), mask(48));
        if (vmaxvq_u16(vorrq_u16(lo, hi))) {
          for (size_t i = start; i < start + 64; ++i)
            if (s[i] == literal[0] && s[i + 1] == literal[1] &&
                s[i + 2] == literal[2])
              return s.substr(i, 3);
        }
        if (last - start == 63) return {};
      }
    }
#endif
    for (; start <= last; ++start) {
      start = filter.next(s, start, last);
      if (start == View::npos) break;
      auto candidate = s.substr(start, n);
      if (n == 3) {
        if (candidate[0] == literal[0] && candidate[1] == literal[1] &&
            candidate[2] == literal[2])
          return candidate;
      } else if (candidate == needle)
        return candidate;
    }
    return {};
  }

 private:
  Capture single_byte(View s, size_t start) const {
    const char* literal = bytes;
#if defined(REXC_DETAIL_SSE2)
    auto len = s.size() - start;
    if (len < 16) {
      for (size_t i = start; i < s.size(); ++i)
        if (s[i] == literal[0]) return s.substr(i, 1);
      return {};
    }
    if (len < 32) {
      auto scan = [&](size_t i) {
        return unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + i)),
            _mm_set1_epi8(literal[0]))));
      };
      auto hits = scan(start) | (scan(s.size() - 16) << (len - 16));
      if (hits) return s.substr(start + std::countr_zero(hits), 1);
      return {};
    }
#endif
    auto pos = s.find(literal[0], start);
    if (pos != View::npos) return s.substr(pos, 1);
    return {};
  }

#ifdef REXC_DETAIL_AVX2
  Capture short_window(View s, size_t start, size_t n) const {
    const char* literal = bytes;
    auto p = s.data() + start;
    auto len = s.size() - start;
    auto scan = [&](size_t i) {
      return unsigned(_mm256_movemask_epi8(_mm256_cmpeq_epi8(
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)),
          _mm256_set1_epi8(literal[0]))));
    };
    if (n == 1) {
      if (auto lo = scan(0)) return s.substr(start + std::countr_zero(lo), 1);
      if (auto hi = scan(len - 32))
        return s.substr(s.size() - 32 + std::countr_zero(hi), 1);
      return {};
    }
    // The final vector ends exactly at the boundary. OR removes
    // duplicate candidate positions in the overlapping lanes.
    auto bits =
        std::uint64_t(scan(0)) | (std::uint64_t(scan(len - 32)) << (len - 32));
    while (bits) {
      size_t i = std::countr_zero(bits);

      if (i > len - n) break;
      if (n >= 16) {
        auto same = [&](size_t j) {
          return _mm_movemask_epi8(_mm_cmpeq_epi8(
              _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + j)),
              _mm_loadu_si128(reinterpret_cast<const __m128i*>(literal + j))));
        };
        if ((same(0) & same(n - 16)) == 65535) return s.substr(start + i, n);
      } else if (s.substr(start + i, n) == View(literal, n))
        return s.substr(start + i, n);
      bits &= bits - 1;
    }
    return {};
  }
#endif

#ifdef REXC_DETAIL_NEON
  // Both windows stay within the candidate. Their union covers all
  // bytes of a 16–32 byte literal, even when the windows overlap.
  bool equal_long(const char* candidate, size_t n) const {
    if (n > 32) return std::memcmp(candidate, bytes, n) == 0;
    auto difference = [&](size_t offset) {
      return veorq_u8(
          vld1q_u8(reinterpret_cast<const std::uint8_t*>(candidate + offset)),
          vld1q_u8(reinterpret_cast<const std::uint8_t*>(bytes + offset)));
    };
    return !vmaxvq_u8(vorrq_u8(difference(0), difference(n - 16)));
  }

  // The caller has proved that at least one 16-byte or longer window fits.
  Capture short_tail(View s, size_t start, size_t n) const {
    const auto last = s.size() - n;
    const char* literal = bytes;
    auto p = s.data();
    // Filter by the final byte, then verify each bounded candidate.
    auto c = vdupq_n_u8(literal[n - 1]);
    while (start <= last && last - start >= 15) {
      auto v =
          vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + start + n - 1));
      auto eq = vceqq_u8(v, c);
      auto bits =
          vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)), 0) &
          0x1111111111111111ULL;
      while (bits) {
        size_t i = start + std::countr_zero(bits) / 4;
        if (equal_long(p + i, n)) return s.substr(i, n);
        bits &= bits - 1;
      }
      start += 16;
    }
    for (; start <= last; ++start)
      if (p[start + n - 1] == literal[n - 1] && equal_long(p + start, n))
        return s.substr(start, n);
    return {};
  }
#endif
};

}  // namespace rexc::detail

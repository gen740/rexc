#pragma once
#include <cstring>

#include "byte_heads.hh"
#include "scan_class.hh"

namespace rexc::detail {

// Collect literal alternatives in source order. Each byte and each branch
// uses at least one instruction, so their storage is bounded by the program.
struct Alternatives {
  static constexpr size_t buckets = 8;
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

  constexpr bool collect(const auto& p, int pc, bool captured) {
    auto n = p.code[pc];
    // A backward edge in the lowered graph is a repetition. Following it
    // here could revisit this split without consuming a byte.
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, n.a, captured) &&
             collect(p, n.b, captured);
    auto first = used;
    bool has_tail = false;
    while (pc) {
      n = p.code[pc];
      if (captured && n.op == Op::save && n.a == 3 && !n.b) break;
      if (n.op != Op::byte || used >= std::size(bytes)) return false;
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
    if (captured && !pc) return false;
    return append(first, has_tail);
  }

  constexpr bool append(size_t first, bool has_tail) {
    if (size_t(count) >= std::size(lengths) || used - first > UINT8_MAX ||
        used == first || (count && extended != has_tail))
      return false;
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
    std::uint8_t low[2][16]{}, high[2][16]{}, offsets[buckets]{};
#ifdef REXC_DETAIL_NEON
    std::uint8_t initial[64]{};
    std::uint8_t third[16]{};
    bool wide = false;
#else
    std::uint8_t initial[16]{};
#endif
    int base = -1;
    bool ready = false, capitals = false;
    size_t offset = 0, gap = 1;

    constexpr void build(const Alternatives& a) {
      if (size_t(a.count) > std::size(offsets)) return;
      // If every branch starts with two scalars of the same UTF-8
      // width, their final bytes discriminate better than lead bytes.
      size_t step = 0;
      for (int i = 0; i < a.count; ++i) {
        auto x = static_cast<unsigned char>(a.bytes[step]);
        size_t w = x >= 240 && x <= 244  ? 4
                   : x >= 224 && x < 240 ? 3
                   : x >= 194 && x < 224 ? 2
                                         : 0;
        if (!w || (i && w != gap) || a.lengths[i] < 2 * w) {
          gap = 1;
          break;
        }
        gap = w;
        step += a.lengths[i];
      }
      this->offset = gap - 1;
      capitals = true;
      int offset = 0;
      for (int i = 0; i < a.count; ++i) {
        if (a.lengths[i] < 2) return;
        capitals &= a.bytes[offset] >= 'A' && a.bytes[offset] <= 'Z';
        offsets[i] = offset;
        for (int j = 0; j < 2; ++j) {
          auto b = static_cast<unsigned char>(
              a.bytes[offset + this->offset + j * gap]);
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
        if (size_t(last - first) < std::size(initial) && last - first < 32) {
#ifdef REXC_DETAIL_NEON
          wide = last - first >= 16;
#endif
          base = first;
          for (int i = 0; i < a.count; ++i)
            initial[a.bytes[offsets[i]] - first] |= 1u << i;
        }
      }
      ready = true;
#ifdef REXC_DETAIL_NEON
      // Check up to three trailing bytes in the first two or three scalars.
      // The first must be a continuation byte for the 64-entry table.
      // The following bytes use only their low nibbles. A positive
      // block still goes through candidates() and full verification.
      if (gap > 1) {
        for (int i = 0; i < a.count; ++i) {
          auto c =
              static_cast<unsigned char>(a.bytes[offsets[i] + this->offset]);
          if ((c & 192) != 128) return;
          initial[c & 63] |= 1u << i;
          if (gap == 2) {
            if (a.lengths[i] < 6) return;
            third[a.bytes[offsets[i] + 5] & 15] |= 1u << i;
          }
        }
        base = 128;
      }
#endif
    }

#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
#if defined(REXC_DETAIL_AVX2)
    static constexpr size_t width = 32;
#else
    static constexpr size_t width = 16;
#endif
    // ASCII capitals have bit 5 clear. Reduce multiple vectors before
    // consulting the prefix tables. False positives only cost a lookup.
    static size_t skip_lower([[maybe_unused]] View text, size_t start) {
#if defined(REXC_DETAIL_NEON)
      for (; text.size() - start >= 64; start += 64) {
        auto p = reinterpret_cast<const std::uint8_t*>(text.data() + start);
        auto a = vandq_u8(vld1q_u8(p), vld1q_u8(p + 16));
        auto b = vandq_u8(vld1q_u8(p + 32), vld1q_u8(p + 48));
        if (!vminvq_u8(vandq_u8(vandq_u8(a, b), vdupq_n_u8(32)))) break;
      }
#elif defined(REXC_DETAIL_AVX2)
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
    template <bool Multi = false>
    size_t skip_pairs([[maybe_unused]] View text, size_t start) const {
#if defined(REXC_DETAIL_NEON)
      auto possible = [&](const std::uint8_t* p) {
        auto x = vsubq_u8(vld1q_u8(p), vdupq_n_u8(base));

        auto next = vld1q_u8(p + (Multi ? gap : 1));
        auto y = vandq_u8(next, vdupq_n_u8(15));
        if constexpr (Multi) {
          auto hits = vandq_u8(vqtbl4q_u8(vld1q_u8_x4(initial), x),
                               vqtbl1q_u8(vld1q_u8(low[1]), y));
          if (gap == 2)
            hits = vandq_u8(
                hits, vqtbl1q_u8(vld1q_u8(third),
                                 vandq_u8(vld1q_u8(p + 4), vdupq_n_u8(15))));
          else
            // Two longer scalars have no spare third byte. Requiring
            // the full second key avoids frequent low-nibble aliases.
            hits &= vqtbl1q_u8(vld1q_u8(high[1]), vshrq_n_u8(next, 4));
          return hits;
        }
        auto heads = wide ? vqtbl2q_u8(vld1q_u8_x2(initial), x)
                          : vqtbl1q_u8(vld1q_u8(initial), x);
        return vandq_u8(heads, vqtbl1q_u8(vld1q_u8(low[1]), y));
      };
      auto lookahead = Multi ? std::max(size_t(5), offset + gap) : 1;
      for (; text.size() - start >= 32 + lookahead; start += 32) {
        auto p = reinterpret_cast<const std::uint8_t*>(text.data() + start +
                                                       (Multi ? offset : 0));
        if (vmaxvq_u8(vorrq_u8(possible(p), possible(p + 16)))) break;
      }
#elif defined(REXC_DETAIL_AVX2)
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
    auto candidates(const char* p, std::uint8_t* bits, size_t gap = 1) const {
#ifdef REXC_DETAIL_NEON
      auto lookup = [&](int j) {
        auto x = vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + j * gap));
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
#elif defined(REXC_DETAIL_WASM)
      auto lookup = [&](int j) {
        auto x = wasm_v128_load(p + j * gap);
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
#elif defined(REXC_DETAIL_AVX2)
      auto table = [](const std::uint8_t* t) {
        return _mm256_broadcastsi128_si256(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(t)));
      };
      auto lookup = [&](int j) {
        auto x =
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + j * gap));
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
        auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j * gap));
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

  // The first prefix need not be a full match. Keep source priority
  // among branches that satisfy the requested end constraint.
  constexpr Capture anchored(View text, bool full) const {
    size_t offset = 0;
    for (int i = 0; i < count; ++i) {
      auto hit = verify(text, i, offset);
      if (!hit.empty() && (!full || hit.size() == text.size())) return hit;
      offset += lengths[i];
    }
    return {};
  }

  Starts starts;
  DistantKeys distant;
  HeadPairs projected;
  Alternatives() = default;

  constexpr explicit Alternatives(const auto& p) {
    if (p.names.size() == 1) build(p, p.entry, false);
  }

  constexpr void build(const auto& p, int entry, bool captured) {
    if (p.code[entry].op != Op::alt || !collect(p, entry, captured)) count = 0;
    prepare();
  }

  constexpr void prepare() {
    if (common && count == 2)
      for (size_t i = 0; i < std::min(lengths[0], lengths[1]); ++i)
        distant.observe(i, bytes[i], bytes[i + lengths[0]]);
    if (count && !common) {
      starts = Starts(first_bytes);
      // Several lower-case words can have very common two-byte
      // prefixes in prose. Select a later column for those choices.
      bool lower = count >= 3 && count <= 8;
      for (int i = 0, offset = 0; lower && i < count; ++i) {
        lower = bytes[offset] >= 'a' && bytes[offset] <= 'z' && lengths[i] >= 3;
        offset += lengths[i];
      }
      if (count > 8 || lower ||
          (count >= 3 && starts.a >= 0 &&
           static_cast<unsigned char>(bytes[0]) < 128)) {
        unsigned width = 8;
        for (int i = 0; i < count; ++i)
          width = std::min(width, unsigned(lengths[i]));
        if (width >= 2) {
          projected.gap = width - 1;
          projected.extra = width > 2 ? width / 2 : 0;
          size_t base = 0;
          for (int i = 0; i < count; ++i) {
            projected.add(i, 0, bytes[base]);
            projected.add(i, 1, bytes[base + projected.gap]);
            if (projected.extra)
              projected.add(i, 2, bytes[base + projected.extra]);
            base += lengths[i];
          }
        }
      }
      if (static_cast<unsigned char>(bytes[0]) >= 194 && count >= 3 &&
          count <= 8)
        starts = Starts{};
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
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_WASM) || \
    defined(REXC_DETAIL_SSSE3)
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

#if defined(REXC_DETAIL_AVX2)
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

#ifdef REXC_DETAIL_NEON
  View two_prefixes(View text, size_t start) const {
    auto pair = [](const char* p) {
      std::uint16_t x;
      std::memcpy(&x, p, 2);
      return vdupq_n_u16(x);
    };
    auto a = pair(bytes), b = pair(bytes + lengths[0]);
    auto candidates = [&](const std::uint8_t* p) {
      auto x = vreinterpretq_u16_u8(vld1q_u8(p));
      return vorrq_u16(vceqq_u16(x, a), vceqq_u16(x, b));
    };
    for (; text.size() - start > 32; start += 32) {
      auto p = reinterpret_cast<const std::uint8_t*>(text.data() + start);
      auto e = candidates(p), o = candidates(p + 1), u = candidates(p + 16),
           v = candidates(p + 17);
      if (!vmaxvq_u16(vorrq_u16(vorrq_u16(e, o), vorrq_u16(u, v)))) continue;
      auto lanes = [](uint16x8_t x, uint16x8_t y) {
        auto z = vbslq_u16(vdupq_n_u16(255), x, y);
        return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(z, 4)), 0);
      };
      for (int half = 0; half < 2; ++half) {
        auto bits = (half ? lanes(u, v) : lanes(e, o)) & 0x1111111111111111ULL;
        for (; bits; bits &= bits - 1) {
          size_t pos = start + half * 16 + std::countr_zero(bits) / 4;
          int rank = text[pos] != bytes[0];
          auto hit = verify(text.substr(pos), rank, rank ? lengths[0] : 0);
          if (!hit.empty()) return hit;
        }
      }
    }
    return by_first(text, start);
  }
#endif
  constexpr View search(View text, size_t start) const {
    if (!std::is_constant_evaluated() && distant.gap) {
      for (auto pos = distant.next(text, start); pos != View::npos;
           pos = distant.next(text, pos + 1))
        if (auto hit = verify_all(text.substr(pos)); !hit.empty()) return hit;
      return {};
    }
    if (!common) {
      if (start >= text.size()) return {};
      // An iterator that has already found a match often advances
      // less than a vector at a time. Prefer exact ready prefixes
      // there, retaining the projection for larger dictionaries.
      if (!std::is_constant_evaluated() && projected.gap &&
          (!start || !filter.ready)) {
        View result;
        projected.next(text, start, [&](size_t i) {
          result = verify_all(text.substr(i));
          return !result.empty();
        });
        return result;
      }
      if (!std::is_constant_evaluated() && starts.a >= 0) {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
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
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
      if (!std::is_constant_evaluated() && filter.ready) {
        constexpr auto width = PrefixFilter::width;
        if (filter.capitals) start = filter.skip_lower(text, start);
        for (; text.size() - start >= width + filter.offset + filter.gap;
             start += width) {
          if (filter.base >= 0) {
#ifdef REXC_DETAIL_NEON
            if (filter.gap > 1)
              start = filter.skip_pairs<true>(text, start);
            else
#endif
              start = filter.skip_pairs(text, start);
            if (text.size() - start < width + filter.offset + filter.gap) break;
          }
          std::uint8_t bits[width]{};
          auto mask = filter.candidates(text.data() + start + filter.offset,
                                        bits, filter.gap);
          while (mask) {
            auto lane = std::countr_zero(mask);
#ifdef REXC_DETAIL_NEON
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

#pragma once
#include <bit>
#include <mutex>

#include "../scan/fixed_mask.hh"
#include "scalar_window.hh"

namespace rexc::unicode::impl {

// Membership pages for repeated scalar predicates. Dense pages share one
// bitmap, so even a property spanning every plane needs only a small index.
struct ScalarRun {
  mutable std::once_flag ready;
  mutable ScalarIndex members;
  mutable std::unique_ptr<ScalarWindow> window;
  unsigned char table[128]{};
  std::vector<unsigned> groups;
  size_t minimum = 0, maximum = 0;
  int set = -1;
  detail::ClassRun ascii;
  unsigned char last_lead = 0;
  unsigned char last_second = 255;

  void prepare(const Set& s) {
    // Transpose eight rows of 16 characters into the nibble table.
    // Single-character searches mark rejected lanes, runs mark members.
    // A non-ASCII run already has the correct zero-initialized tables.
    if (maximum == 1 || s.ascii.words[0] || s.ascii.words[1]) {
      for (unsigned row = 0; row < 8; ++row) {
        auto bits = unsigned(s.ascii.words[row / 4] >> (16 * (row % 4)));
        for (unsigned col = 0; col < 16; ++col) {
          auto member = (bits >> col) & 1;
          table[16 * row + col] = member;
          ascii.masks[col] |= (member ^ unsigned(maximum == 1)) << row;
        }
      }
    }
    unsigned max = s.spans.empty() ? 0 : s.spans.back().hi;
    if (max >= 65536) last_second = 128 + ((max >> 12) & 63);
    last_lead = max < 128     ? 127
                : max < 2048  ? 192 + (max >> 6)
                : max < 65536 ? 224 + (max >> 12)
                              : 240 + (max >> 18);
  }

  // Skip blocks containing only continuation bytes and leading bytes
  // above the largest possible member of this predicate.
  size_t skip_planes([[maybe_unused]] View s, size_t pos) const {
#if defined(REXC_DETAIL_AVX2)
    // The only bytes we can rule out are continuations and leads above
    // the largest member. In particular, never skip ASCII after malformed input.
    auto skip = [&](const char* p) {
      auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      auto continuation = _mm256_cmpgt_epi8(_mm256_set1_epi8(-64), x);
      auto high = _mm256_cmpgt_epi8(x, _mm256_set1_epi8(char(last_lead)));
      return _mm256_and_si256(x, _mm256_or_si256(continuation, high));
    };
    for (; s.size() - pos >= 64; pos += 64) {
      auto p = s.data() + pos;
      if (_mm256_movemask_epi8(_mm256_and_si256(skip(p), skip(p + 32))) != -1)
        break;
    }
#elif defined(REXC_DETAIL_NEON)
    auto skip = [&](const std::uint8_t* p) {
      auto x = vld1q_u8(p);
      auto cont = vceqq_u8(vandq_u8(x, vdupq_n_u8(192)), vdupq_n_u8(128));
      return vorrq_u8(cont, vcgtq_u8(x, vdupq_n_u8(last_lead)));
    };
    for (; s.size() - pos >= 64; pos += 64) {
      auto p = reinterpret_cast<const std::uint8_t*>(s.data() + pos);
      auto lo = vandq_u8(skip(p), skip(p + 16));
      auto hi = vandq_u8(skip(p + 32), skip(p + 48));
      if (!vminvq_u8(vandq_u8(lo, hi))) break;
    }
#endif
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3)
    for (; s.size() - pos >= 16; pos += 16) {
#ifdef REXC_DETAIL_NEON
      auto x = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + pos));
      auto lead = vcgeq_u8(x, vdupq_n_u8(192));
      if (vmaxvq_u8(
              vorrq_u8(vcltq_u8(x, vdupq_n_u8(128)),
                       vandq_u8(lead, vcleq_u8(x, vdupq_n_u8(last_lead))))))
        break;
#else
      auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + pos));
      if (_mm_movemask_epi8(x) != 65535) break;
      auto lead = _mm_cmpgt_epi8(x, _mm_set1_epi8(-65));
      if (_mm_movemask_epi8(_mm_andnot_si128(
              _mm_cmpgt_epi8(x, _mm_set1_epi8(char(last_lead))), lead)))
        break;
#endif
    }
#endif
    return pos;
  }

  void index(const Set& s) const {
    // Counts, ordered widths and long bounded runs use the direct
    // two-byte pages after the first matching scalar.
    members.build(s.spans, maximum == 1 || !groups.empty() ||
                               (minimum >= 8 && maximum != View::npos));
    if (minimum >= 2 && maximum == View::npos && !s.ascii.words[0] &&
        !s.ascii.words[1]) {
      window = std::make_unique<ScalarWindow>();
      window->build(s, nullptr);
    }
  }

  // In an ordered list of whole-run captures the first branch fitting
  // the available length wins. Restrict the fast path to consecutive
  // descending widths, with the exact same predicate at every position.
  bool choices(const Compiler& c, const Alphabet& a) {
    using detail::Op;
    const auto& tree = c.tree;
    if (tree[c.root].op != Op::alt) return false;
    std::vector<int> todo{c.root};
    std::vector<unsigned> ids;
    int id = -1;
    size_t width = 0;
    while (!todo.empty()) {
      auto n = tree[todo.back()];
      todo.pop_back();
      if (n.op == Op::alt) {
        todo.push_back(n.b);
        todo.push_back(n.a);
        continue;
      }
      if (n.op != Op::group) return false;
      auto r = tree[n.a];
      if (r.op != Op::repeat || r.b != r.c || !r.b || tree[r.a].op != Op::byte)
        return false;
      auto index = tree[r.a].a;
      if (id < 0) {
        id = index;
        width = r.b;
      } else {
        if (size_t(r.b) + ids.size() != width) return false;
        auto& x = a.sets[id].spans;
        auto& y = a.sets[index].spans;
        if (!same_ranges(x, y)) return false;
      }
      ids.push_back(n.b);
    }
    set = id;
    groups = std::move(ids);
    maximum = width;
    minimum = width + 1 - groups.size();
    return true;
  }

  bool has(int c) const {
    if (c < 128) return c >= 0 && table[c];
    return members.has(c);
  }

  // A positive unbounded run starts exactly when the predicate
  // changes from false to true. Reuse the rejecting scalar as a separator.
  size_t count_runs(const Set& s, View text) const {
    std::call_once(ready, [&] { index(s); });
    size_t total = 0;
    bool inside = false;
    // A block of leading bytes above the class maximum and continuation
    // bytes separates two runs. Check at scalar boundaries in batches to
    // keep the common decoder loop free of per-character range probes.
    if (last_lead >= 192 && last_lead < 244 && text.size() >= 128) {
      for (size_t i = 0; i < text.size();) {
        if (static_cast<unsigned char>(text[i]) > last_lead) {
          const size_t next = skip_planes(text, i);
          if (next != i) {
            i = next;
            inside = false;
            if (i == text.size()) break;
          }
        }
        const size_t stop = i + std::min<size_t>(32, text.size() - i);
        do {
          bool hit = has(utf8::impl::read(text, i));
          total += hit & !inside;
          inside = hit;
        } while (i < stop);
      }
      return total;
    }
    for (size_t i = 0; i < text.size();) {
      bool hit = has(utf8::impl::read(text, i));
      total += hit & !inside;
      inside = hit;
    }
    return total;
  }

  // Called after a two-byte hit, so the direct pages exist. Stop
  // before the first nonmember, malformed sequence or wider scalar.
  [[gnu::always_inline]] void consume_pairs(View text, size_t& pos,
                                            size_t& count, size_t limit) const {
    if constexpr (std::endian::native == std::endian::little) {
      // Validate four complete two-byte scalars before indexing
      // their property pages. Adding 254 carries into bit 8
      // exactly when the lead payload is >= 2 (no C0/C1).
      constexpr auto lanes = 0x0001000100010001ULL;
      while (limit - count >= 4 && text.size() - pos >= 8) {
        std::uint64_t w;
        std::memcpy(&w, text.data() + pos, sizeof(w));
        if ((w & (0xc0e0u * lanes)) != 0x80c0u * lanes ||
            (((w & (31 * lanes)) + 254 * lanes) & (256 * lanes)) != 256 * lanes)
          break;
        auto member = [&](unsigned shift) {
          auto pair = unsigned(w >> shift);
          auto mask = members.bits[2 + ((pair >> 2) & 7)].words[pair & 3];
          return (mask >> ((pair >> 8) & 63)) & 1;
        };
        if (!(member(0) & member(16) & member(32) & member(48))) break;
        pos += 8;
        count += 4;
      }
    }
    while (count < limit && text.size() - pos >= 2) {
      auto a = static_cast<unsigned char>(text[pos]);
      auto b = static_cast<unsigned char>(text[pos + 1]);
      if (a < 194 || a >= 224 || (b & 192) != 128 ||
          !(members.bits[2 + (a - 192) / 4].words[a & 3] &
            (std::uint64_t(1) << (b & 63))))
        break;
      pos += 2;
      ++count;
    }
  }

  // A valid four-byte scalar fixes the first three bytes of a
  // 64-scalar block. When the whole block belongs to the set, only the
  // continuation tag of each final byte needs checking. Leave incomplete
  // or malformed tails to the decoder.
  size_t same_prefix(View text, size_t first, unsigned c, size_t limit) const {
    if constexpr (std::endian::native != std::endian::little) return 0;
    if (members.bits[members.pages[c >> 8]].words[(c >> 6) & 3] !=
        ~std::uint64_t{})
      return 0;
    std::uint32_t prefix;
    std::memcpy(&prefix, text.data() + first, 4);
    constexpr std::uint32_t fixed = 0xc0ffffffu;
    auto next = text.data() + first + 4;
    limit = std::min(limit, (text.size() - first - 4) / 4);
    size_t n = 0;
#ifdef REXC_DETAIL_NEON
    // The low six bits of the final byte select a member of the
    // proven block. Every other bit must match the validated scalar.
    auto different = [&](size_t i) {
      auto p = reinterpret_cast<const std::uint8_t*>(next + 4 * i);
      return veorq_u32(vreinterpretq_u32_u8(vld1q_u8(p)), vdupq_n_u32(prefix));
    };
    for (; limit - n >= 8; n += 8) {
      auto diff = vorrq_u32(different(n), different(n + 4));
      if (vmaxvq_u32(vandq_u32(diff, vdupq_n_u32(fixed)))) break;
    }
#endif
    constexpr std::uint64_t mask = std::uint64_t(fixed) * 0x100000001ULL;
    auto key = std::uint64_t(prefix) * 0x100000001ULL;
    while (limit - n >= 2) {
      std::uint64_t pair;
      std::memcpy(&pair, next + 4 * n, 8);
      if ((pair ^ key) & mask) break;
      n += 2;
    }
    // An odd final lane can finish the block before a new prefix.
    if (n < limit) {
      std::uint32_t last;
      std::memcpy(&last, next + n * 4, 4);
      if (!((last ^ prefix) & fixed)) ++n;
    }
    return n;
  }

  static bool covers_four(const Set& s) {
    return std::endian::native == std::endian::little && !s.spans.empty() &&
           s.spans.back().lo <= 0x10000 && s.spans.back().hi == 0x10ffff;
  }

  // Both counting and unbounded runs can skip membership checks here.
  // Only commit complete packets. Scalar decoding handles a broken pair.
  [[gnu::noinline]] static size_t consume_four(View text, size_t& pos) {
    const auto start = pos;
#ifdef REXC_DETAIL_NEON
    // Reverse each byte pair to put the lead and first continuation
    // in the low half as a number in [0xf090, 0xf48f]. Check the high
    // two bits of all three continuations independently.
    auto invalid = [&](size_t at) {
      auto p = reinterpret_cast<const std::uint8_t*>(text.data() + at);
      auto value = vreinterpretq_u32_u8(vrev16q_u8(vld1q_u8(p)));
      auto range = vsubq_u32(value, vdupq_n_u32(0xf090u));
      auto tags = veorq_u32(value, vdupq_n_u32(0x80800080u));
      return vorrq_u32(vandq_u32(range, vdupq_n_u32(0xfc00u)),
                       vandq_u32(tags, vdupq_n_u32(0xc0c000c0u)));
    };
    while (text.size() - pos >= 32) {
      if (vmaxvq_u32(vorrq_u32(invalid(pos), invalid(pos + 16)))) break;
      pos += 32;
    }
#elif defined(REXC_DETAIL_AVX2)
    // Swap each byte pair. The low word then holds the two leading
    // bytes in lexical order, just as in the NEON validator.
    const auto reverse = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14));
    while (text.size() - pos >= 32) {
      auto bytes = _mm256_loadu_si256(
          reinterpret_cast<const __m256i*>(text.data() + pos));
      auto value = _mm256_shuffle_epi8(bytes, reverse);
      auto range = _mm256_sub_epi32(value, _mm256_set1_epi32(0xf090));
      auto tags = _mm256_xor_si256(value, _mm256_set1_epi32(0x80800080u));
      auto bad = _mm256_or_si256(
          _mm256_and_si256(range, _mm256_set1_epi32(0xfc00)),
          _mm256_and_si256(tags, _mm256_set1_epi32(0xc0c000c0u)));
      if (!_mm256_testz_si256(bad, bad)) break;
      pos += 32;
    }
#endif
    auto legal = [](std::uint32_t w) {
      unsigned prefix = (w & 255) * 256 + ((w >> 8) & 255);
      return prefix - 0xf090u < 0x400u;
    };
    while (text.size() - pos >= 8) {
      std::uint64_t w;
      std::memcpy(&w, text.data() + pos, 8);
      if ((w & 0xc0c0c000c0c0c000ULL) != 0x8080800080808000ULL ||
          !legal(std::uint32_t(w)) || !legal(w >> 32))
        break;
      pos += 8;
    }
    return (pos - start) / 4;
  }

  // First-hit and count share decoding and the rejection filter. Only
  // count can consume multiple hits without exposing individual spans.
  template <bool Count>
  auto scan_scalars(const Set& s, View text, size_t i) const
      -> std::conditional_t<Count, size_t, detail::Capture> {
    size_t total = 0;
    std::call_once(ready, [&] { index(s); });
    const bool supplementary = Count && covers_four(s);
    while (i < text.size()) {
#if defined(REXC_DETAIL_AVX2)
      // Keep the next load independent of the lane mask. Resolve the
      // first possible match or non-ASCII byte only on positive blocks.
      while (text.size() - i >= 64) {
        auto lo = ascii.outside(text.data() + i);
        auto hi = ascii.outside(text.data() + i + 32);
        if (_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) break;
        i += 64;
      }
      if (i == text.size()) break;
      if (text.size() - i >= 32) {
        unsigned lanes = _mm256_movemask_epi8(ascii.outside(text.data() + i));
        if (!lanes) {
          i += 32;
          continue;
        }
        i += std::countr_zero(lanes);
      }
#elif defined(REXC_DETAIL_NEON)
      while (text.size() - i >= 32 && ascii.vector_test(text.substr(i, 32)))
        i += 32;
      if (i == text.size()) break;
      if (text.size() - i >= 16 && ascii.vector_test(text.substr(i, 16))) {
        i += 16;
        continue;
      }
#elif defined(REXC_DETAIL_SSSE3) || defined(REXC_DETAIL_WASM)
      if (text.size() - i >= 16 && ascii.vector_test(text.substr(i, 16))) {
        i += 16;
        continue;
      }
#endif
      auto block = i;
      bool negative = true;
      const auto stop = i + std::min<size_t>(16, text.size() - i);
      while (i < stop) {
        auto begin = i;
        int c = static_cast<unsigned char>(text[i]);
        if (c < 128)
          ++i;
        else {
          c = utf8::impl::scalar(text, i);
          if (c < 0) {
            i = begin + 1;
            negative = false;
            continue;
          }
        }
        if (has(c)) {
          if constexpr (!Count) {
            return text.substr(begin, i - begin);
          } else {
            ++total;
            if (c >= 128 && c < 2048) {
              consume_pairs(text, i, total, View::npos);
            } else if (c >= 0x10000) {
              if (supplementary)
                total += consume_four(text, i);
              else {
                auto extra = same_prefix(text, begin, c, View::npos);
                total += extra;
                i += 4 * extra;
              }
            }
            negative = false;
          }
        }
      }
      // Reuse a rejected block only when both ends are scalar boundaries.
      if (negative && i - block == 16) {
        while (text.size() - i >= 16 &&
               !std::memcmp(text.data() + block, text.data() + i, 16))
          i += 16;
      }
    }
    if constexpr (Count) return total;
    return {};
  }

  detail::Capture scalar(const Set& s, View text, size_t i) const {
    return scan_scalars<false>(s, text, i);
  }

  size_t count_scalars(const Set& s, View text) const {
    return scan_scalars<true>(s, text, 0);
  }

  detail::Capture search(const Set& s, View text, size_t pos,
                         size_t& group) const {
    if (minimum == 1 && maximum == 1 && groups.empty())
      return scalar(s, text, pos);
    if (minimum >= 8 && maximum != View::npos)
      return scan<true>(s, text, pos, group);
    return scan<false>(s, text, pos, group);
  }

  template <bool LongBound>
  detail::Capture scan(const Set& s, View text, size_t pos,
                       size_t& group) const {
    size_t start = pos, count = 0;
    std::call_once(ready, [&] { index(s); });
    if (window && text.size() - pos >= 256) {
      // Both leading scalars must be present. Confirm complete encodings
      // before entering the normal greedy run at the first possible start.
      for (; text.size() - pos >= 32; pos += 27) {
        unsigned mask = window->candidates(text.data() + pos, false, true);
        for (; mask; mask &= mask - 1) {
          auto at = pos + std::countr_zero(mask);
          auto next = at;
          if (has(utf8::impl::read(text, next)) &&
              has(utf8::impl::read(text, next))) {
            pos = at;
            break;
          }
        }
        if (mask) break;
      }
      start = pos;
    }
    auto result = [&](size_t end) {
      if (!groups.empty()) group = groups[maximum - count];
      return text.substr(start, end - start);
    };
    // LongBound is always finite. Keep the unbounded ASCII and UTF-8
    // scanners out of the bounded loop, even when it is not inlined.
    const bool unbounded = !LongBound && maximum == View::npos;
    const bool supplementary = unbounded && covers_four(s);
    while (pos < text.size()) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
      if (unbounded && static_cast<unsigned char>(text[pos]) < 128) {
        // A predicate covering all ASCII only needs the high bits.
        // Otherwise use the shared class masks for complete blocks.
        auto first = pos;
        if ((s.ascii.words[0] & s.ascii.words[1]) == ~std::uint64_t{}) {
          while (text.size() - pos >= 32 &&
                 detail::FixedMask::ascii_block(text.data() + pos))
            pos += 32;
        } else {
          pos = ascii.skip_blocks(text, pos);
        }
        count += pos - first;
        if (pos == text.size()) break;
      }
#endif
      if (supplementary && static_cast<unsigned char>(text[pos]) >= 0xf0) {
        count += consume_four(text, pos);
        if (pos == text.size()) break;
      }
      // Even the shortest possible match covers at least minimum bytes.
      // A nonmember in that window excludes every start through it.
      if (LongBound && !count) {
        if (text.size() - pos < minimum) return {};
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSE2)
        // A non-ASCII scalar takes at least two bytes. If a rejected
        // ASCII byte ends this prefix within 16 bytes, the run cannot
        // contain the eight scalars required by LongBound.
        if (minimum <= 16 && text.size() - pos >= 16 &&
            static_cast<unsigned char>(text[pos]) >= 128) {
          auto p = reinterpret_cast<const std::uint8_t*>(text.data() + pos);
#ifdef REXC_DETAIL_NEON
          auto i =
              detail::first_true_lane(vcltq_u8(vld1q_u8(p), vdupq_n_u8(128)));
#else
          auto bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
          auto i = std::countr_one(unsigned(_mm_movemask_epi8(bytes)));
#endif
          if (i < 16 && !table[p[i]]) {
            start = pos += i + 1;
            continue;
          }
        }
#endif
        const size_t edge = pos + minimum;
        auto probe = static_cast<unsigned char>(text[edge - 1]);
        if (probe < 128 && !table[probe]) {
          start = pos = edge;
          continue;
        }
        // Probe a wide window only if two more windows remain to
        // amortize the decoding. Back up to the scalar covering the
        // last byte. An invalid lead may precede another valid start.
        if (probe >= 128 && minimum > 16 &&
            (text.size() - edge) / 2 >= minimum) {
          auto at = edge - 1;
          for (unsigned i = 0; i < 3 && (text[at] & 0xc0) == 0x80; ++i) --at;
          if (!has(utf8::impl::read(text, at))) {
            start = pos = std::max(at, edge);
            continue;
          }
        }
      }
      if (!count && minimum &&
          static_cast<unsigned char>(text[pos]) > last_lead &&
          last_lead >= 192) {
        auto next = skip_planes(text, pos);
        if (next != pos) {
          start = pos = next;
          continue;
        }
      }
      // Four-byte sequences above the last populated 4K page.
      // Require a valid continuation so malformed bytes cannot hide starts.
      if (!count && minimum && last_lead >= 240 && text.size() - pos >= 16 &&
          static_cast<unsigned char>(text[pos]) == last_lead) {
        auto off = pos;
        while (text.size() - off >= 16) {
          bool skip = true;
          for (unsigned j = 0; j < 16; j += 4) {
            auto q =
                reinterpret_cast<const unsigned char*>(text.data() + off + j);
            skip &= q[0] == last_lead && q[1] > last_second && q[1] < 192 &&
                    (q[2] & 192) == 128 && (q[3] & 192) == 128;
          }
          if (!skip) break;
          off += 16;
        }
        if (off != pos) {
          pos = start = off;
          continue;
        }
      }
      auto before = pos;
      int c = static_cast<unsigned char>(text[pos]);
      if (c < 128)
        ++pos;
      else if (c >= 194 && c < 224 && pos + 1 < text.size() &&
               (text[pos + 1] & 0xc0) == 128) {
        c = (c - 192) * 64 + (text[pos + 1] & 63);
        pos += 2;
      } else
        c = utf8::impl::scalar(text, pos);
      if (!has(c)) {
        if (count >= minimum) return result(before);
        if (c < 0) pos = before + 1;
        start = pos;
        count = 0;
      } else {
        if (++count == maximum) return result(pos);
        if constexpr (LongBound) {
          // A pair of UTF-8 bytes selects one 64-bit word in the page
          // table. Consume consecutive members without repeated block
          // comparisons when the scalars differ.
          if (c >= 128 && c < 2048 && text.size() - pos >= 2 &&
              std::memcmp(text.data() + before, text.data() + pos, 2)) {
            consume_pairs(text, pos, count, maximum);
            if (count == maximum) return result(pos);
            continue;
          }
          if (c >= 0x10000) {
            auto extra = same_prefix(text, before, c, maximum - count);
            count += extra;
            pos += 4 * extra;
            if (count == maximum) return result(pos);
            if (extra) continue;
          }
          // A byte-identical block of complete copies of an accepted scalar
          // advances the count without decoding or probing its property again.
          size_t step = pos - before, copies = 1;
          while (step <= text.size() - pos && copies <= maximum - count &&
                 !std::memcmp(text.data() + before, text.data() + pos, step)) {
            pos += step;
            count += copies;
            if (count == maximum) return result(pos);
            if (step < 32) {
              step *= 2;
              copies *= 2;
            }
          }
        } else {
          // Ordered widths share a predicate. Consume members of one
          // encoding width up to the longest branch, then select a group.
          if (groups.empty()) continue;
          if (c >= 128 && c < 2048) {
            consume_pairs(text, pos, count, maximum);
            if (count == maximum) return result(pos);
          } else if (c < 128) {
            auto stop = pos + std::min(maximum - count, text.size() - pos);
            auto first = pos;
            while (pos < stop && static_cast<unsigned char>(text[pos]) < 128 &&
                   table[static_cast<unsigned char>(text[pos])])
              ++pos;
            count += pos - first;
            if (count == maximum) return result(pos);
          }
        }
      }
    }
    if (count >= minimum) return result(pos);
    return {};
  }
};

}  // namespace rexc::unicode::impl

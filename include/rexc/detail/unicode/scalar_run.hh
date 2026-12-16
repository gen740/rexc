#pragma once
#include <mutex>

#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Membership pages for repeated scalar predicates. Dense pages share one
// bitmap, so even a property spanning every plane needs only a small index.
struct ScalarRun {
  mutable std::once_flag ready;
  mutable std::vector<std::uint16_t> pages;
  mutable std::vector<detail::Bits> bits;
  unsigned char table[128]{};
  std::vector<unsigned> groups;
  size_t minimum = 0, maximum = 0;
  int set = -1;
  detail::ClassRun ascii;
  unsigned char last_lead = 0;
  unsigned char last_second = 255;

  void prepare(const Set& s) {
    for (int i = 0; i < 128; ++i) {
      table[i] = s.ascii.has(i);
      if (table[i] == (maximum != 1)) ascii.masks[i & 15] |= 1 << (i >> 4);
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
    if (s.spans.empty() || s.spans.back().hi < 128) return;
    pages.resize((s.spans.back().hi >> 8) + 1);
    bits.resize(2);
    bits[1].invert();
    for (auto r : s.spans) {
      for (int i = r.lo >> 8; i <= r.hi >> 8; ++i) {
        int lo = std::max(0, r.lo - (i << 8)),
            hi = std::min(255, r.hi - (i << 8));
        auto& page = pages[i];
        if (lo == 0 && hi == 255)
          page = 1;
        else {
          if (!page) {
            page = std::uint16_t(bits.size());
            bits.emplace_back();
          }
          bits[page].range(lo, hi);
        }
      }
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
        if (x.size() != y.size() || !std::equal(x.begin(), x.end(), y.begin(),
                                                [](Interval u, Interval v) {
                                                  return u.lo == v.lo &&
                                                         u.hi == v.hi;
                                                }))
          return false;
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
    size_t page = c >> 8;
    return page < pages.size() && bits[pages[page]].has(c & 255);
  }

  // Both first-hit and bulk scans share the UTF-8 decoder and rejection
  // filter. Keep the page lookup and cursor live across adjacent hits.
  template <class Visit>
  void scan_scalars(const Set& s, View text, size_t i, Visit visit) const {
    std::call_once(ready, [&] { index(s); });
    while (i < text.size()) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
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
          if (visit(begin, i - begin)) return;
          negative = false;
        }
      }
      // Reuse a rejected block only when both ends are scalar boundaries.
      if (negative && i - block == 16) {
        while (text.size() - i >= 16 &&
               !std::memcmp(text.data() + block, text.data() + i, 16))
          i += 16;
      }
    }
  }

  detail::Capture scalar(const Set& s, View text, size_t i) const {
    detail::Capture hit;
    scan_scalars(s, text, i, [&](size_t start, size_t length) {
      hit = text.substr(start, length);
      return true;
    });
    return hit;
  }

  detail::Capture search(const Set& s, View text, size_t pos,
                         size_t& group) const {
    if (minimum == 1 && maximum == 1 && groups.empty())
      return scalar(s, text, pos);
    if (minimum >= 16 && maximum != View::npos)
      return scan<true>(s, text, pos, group);
    return scan<false>(s, text, pos, group);
  }

  template <bool LongBound>
  detail::Capture scan(const Set& s, View text, size_t pos,
                       size_t& group) const {
    size_t start = pos, count = 0;
    std::call_once(ready, [&] { index(s); });
    auto result = [&](size_t end) {
      if (!groups.empty()) group = groups[maximum - count];
      return text.substr(start, end - start);
    };
    while (pos < text.size()) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
      if (maximum == View::npos) {
        while (text.size() - pos >= 32 &&
               ascii.vector_test(text.substr(pos, 32))) {
          pos += 32;
          count += 32;
        }
        if (pos == text.size()) break;
      }
#endif
      // A rejected ASCII byte within the minimum byte window rules out
      // every start up to and including it, even for variable-width input.
      if (LongBound && !count) {
        if (text.size() - pos < minimum) return {};
        auto probe = static_cast<unsigned char>(text[pos + minimum - 1]);
        if (probe < 128 && !table[probe]) {
          start = pos += minimum;
          continue;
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
            while (text.size() - pos >= 2) {
              auto a = static_cast<unsigned char>(text[pos]);
              auto b = static_cast<unsigned char>(text[pos + 1]);
              if (a < 194 || a >= 224 || (b & 192) != 128 ||
                  !has((a - 192) * 64 + (b & 63)))
                break;
              pos += 2;
              if (++count == maximum) return result(pos);
            }
            continue;
          }
        }
        // A byte-identical block of complete copies of an accepted scalar
        // advances the count without decoding or probing its property again.
        if constexpr (LongBound) {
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
        }
      }
    }
    if (count >= minimum) return result(pos);
    return {};
  }
};

}  // namespace rexc::unicode::impl

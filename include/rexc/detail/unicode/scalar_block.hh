#pragma once
#include "../base/util.hh"
#include "../scan/scan.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// A run of one transition column can span thousands of different scalars.
// Compare their encodings directly. Within a fixed width, UTF-8 preserves
// scalar order provided the continuation bits and scalar bounds are checked.
struct ScalarBlock {
  unsigned column;
  int first, last;
  unsigned low, high;
  size_t stride;
  bool by_page;
  detail::Bits members;

  static constexpr unsigned encode(unsigned cp, size_t n) {
    if (n == 1) return cp;
    unsigned bytes = 0;
    for (size_t i = 0; i + 1 < n; ++i, cp >>= 6)
      bytes |= (128 | (cp & 63)) << (8 * i);
    return bytes | ((256 - (256 >> n) + cp) << (8 * (n - 1)));
  }

  // Intervals never cross a UTF-8 width change or the surrogate range.
  // For fragmented alphabets cache a single 256-scalar membership bitmap.
  ScalarBlock(const auto& table, unsigned col, int cp)
      : column(col), first(cp), last(cp), stride(utf8::impl::width(cp)) {
    int bottom = cp < 2048     ? 128
                 : cp < 0xd800 ? 2048
                 : cp < 65536  ? 0xe000
                               : 65536;
    int top = cp < 2048     ? 2047
              : cp < 0xd800 ? 0xd7ff
              : cp < 65536  ? 65535
                            : 0x10ffff;
    while (first > bottom && table.lookup(first - 1) == col) {
      --first;
      if (table.pages[first >> 8] == col)
        first = base::max(bottom, first & ~255);
    }
    while (last < top && table.lookup(last + 1) == col) {
      ++last;
      if (table.pages[last >> 8] == col) last = base::min(top, last | 255);
    }
    by_page = (first >> 8) == (last >> 8) && last - first < 255;
    if (by_page) {
      first = base::max(bottom, cp & ~255);
      last = cp | 255;
      for (int i = first; i <= last; ++i)
        if (table.lookup(i) == col) members.set(i & 255);
    }
    low = encode(first, stride);
    high = encode(last, stride);
  }

  // Frozen ranges already supply a maximal interval. Restrict the
  // packed comparison to this encoding width and exclude surrogates.
  ScalarBlock(Interval r, int cp)
      : column(0),
        first(r.lo),
        last(r.hi),
        stride(utf8::impl::width(cp)),
        by_page(false) {
    first = base::max(first, cp < 2048     ? 128
                             : cp < 0xd800 ? 2048
                             : cp < 65536  ? 0xe000
                                           : 65536);
    last = base::min(last, cp < 2048     ? 2047
                           : cp < 0xd800 ? 0xd7ff
                           : cp < 65536  ? 65535
                                         : 0x10ffff);
    low = encode(first, stride);
    high = encode(last, stride);
  }

  template <int N, bool Page>
  size_t skip(View text, size_t at) const {
    auto ptr = reinterpret_cast<const unsigned char*>(text.data());
    constexpr unsigned bits = N == 2 ? 0xc0 : N == 3 ? 0xc0c0 : 0xc0c0c0;
    auto valid = [&](const unsigned char* p) {
      // Read exactly N bytes. These loads also work at unaligned offsets.
      unsigned v = unsigned(p[0]) * 256 + p[1];
      if constexpr (N >= 3) v = v * 256 + p[2];
      if constexpr (N == 4) v = v * 256 + p[3];
      if constexpr (Page) {
        return ((v ^ low) & ~0x33fu) == 0 &&
               members.has(((v >> 2) & 192) | (v & 63));
      } else {
        return v - low <= high - low && ((v ^ 0x808080) & bits) == 0;
      }
    };
    while (text.size() - at >= 4 * N) {
      auto p = ptr + at;
      if (!(unsigned(valid(p)) & unsigned(valid(p + N)) &
            unsigned(valid(p + 2 * N)) & unsigned(valid(p + 3 * N))))
        break;
      at += 4 * N;
    }
    return at;
  }

  size_t skip(View s, size_t at) const {
    if (stride == 2)
      return by_page ? skip<2, true>(s, at) : skip<2, false>(s, at);
    if (stride == 3)
      return by_page ? skip<3, true>(s, at) : skip<3, false>(s, at);
    return by_page ? skip<4, true>(s, at) : skip<4, false>(s, at);
  }
};

// A small subset of a transition column can be recognized by checking
// adjacent bytes in parallel. Each byte has one incoming and one outgoing
// trie state. Zero separates scalars. The unused state 15 rejects a byte.
// Learn only complete, validated scalars from this call. When two prefixes
// need conflicting edges, the regular scalar walk takes over.
struct ScalarAlphabet {
  static constexpr unsigned invalid = 15;
  alignas(16) unsigned char transitions[256];
  unsigned states = 1;
  unsigned char degree[16]{};
  bool shared[16]{};

  ScalarAlphabet(const unsigned char* ascii, unsigned col) {
    for (unsigned i = 0; i < 128; ++i)
      transitions[i] = ascii[i] == col ? 0 : invalid;
    base::fill_n(transitions + 128, 128, invalid);
  }

  explicit ScalarAlphabet(const detail::Bits& ascii) {
    for (unsigned i = 0; i < 128; ++i)
      transitions[i] = ascii.has(i) ? 0 : invalid;
    base::fill_n(transitions + 128, 128, invalid);
  }

  // On failure discard the entire table, including any incomplete path.
  bool add(const unsigned char* p, unsigned n) {
    unsigned src = 0;
    for (unsigned i = 0; i < n; ++i) {
      auto& edge = transitions[p[i]];
      if (edge != invalid) {
        if ((edge & 15) != src || bool(edge >> 4) != (i + 1 < n)) return false;
        src = edge >> 4;
        continue;
      }
      if (shared[src]) return false;
      unsigned dest = 0;
      if (i + 1 < n) {
        auto next = transitions[p[i + 1]];
        // Only share a state whose sole exit is the required last byte.
        // Freeze its outgoing edge so no other prefix gains a new suffix.
        if (i + 2 == n && next < invalid && degree[next] == 1) {
          dest = next;
          shared[dest] = true;
        } else {
          if (states == invalid) return false;
          dest = states++;
        }
      }
      ++degree[src];
      edge = (dest << 4) | src;
      src = dest;
    }
    return true;
  }

  size_t skip(View text, size_t pos) const {
    auto p = reinterpret_cast<const unsigned char*>(text.data());
#ifdef REXC_DETAIL_NEON
    auto t0 = vld1q_u8_x4(transitions);
    auto t1 = vld1q_u8_x4(transitions + 64);
    auto t2 = vld1q_u8_x4(transitions + 128);
    auto t3 = vld1q_u8_x4(transitions + 192);
    auto prev = vdupq_n_u8(0);
    for (; text.size() - pos >= 16; pos += 16) {
      auto x = vld1q_u8(p + pos);
      auto a = vqtbl4q_u8(t0, x);
      auto b = vqtbl4q_u8(t1, vsubq_u8(x, vdupq_n_u8(64)));
      auto c = vqtbl4q_u8(t2, vsubq_u8(x, vdupq_n_u8(128)));
      auto d = vqtbl4q_u8(t3, vsubq_u8(x, vdupq_n_u8(192)));
      auto edges = vorrq_u8(vorrq_u8(a, b), vorrq_u8(c, d));
      auto in = vandq_u8(edges, vdupq_n_u8(15));
      auto out = vshrq_n_u8(vextq_u8(prev, edges, 15), 4);
      if (vmaxvq_u8(veorq_u8(in, out))) break;
      prev = edges;
    }
    bool partial = vgetq_lane_u8(prev, 15) >> 4;
#else
    unsigned carry = 0;
    for (; text.size() - pos >= 4; pos += 4) {
      auto q = p + pos;
      unsigned edges = unsigned(transitions[q[0]]) |
                       (unsigned(transitions[q[1]]) << 8) |
                       (unsigned(transitions[q[2]]) << 16) |
                       (unsigned(transitions[q[3]]) << 24);
      if ((edges ^ (edges << 4) ^ carry) & 0x0f0f0f0f) break;
      carry = edges >> 28;
    }
    bool partial = carry;
#endif
    // An edge may cross a block boundary. Never skip an incomplete scalar.
    if (partial) do {
        --pos;
      } while ((p[pos] & 192) == 128);
    return pos;
  }
};

}  // namespace rexc::unicode::impl

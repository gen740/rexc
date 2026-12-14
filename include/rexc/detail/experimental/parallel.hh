#pragma once
#include <algorithm>
#include <bit>
#include <string>

#include "../program.hh"
#include "../simd.hh"

namespace rexc::experimental::impl {

using namespace rexc::detail;

#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3)
using Byte = unsigned char;
#if defined(REXC_DETAIL_NEON)
using V = uint8x16_t;

inline V load(const Byte* p) { return vld1q_u8(p); }

inline V select16(V table, V index) { return vqtbl1q_u8(table, index); }

inline V low(V b) { return vandq_u8(b, vdupq_n_u8(15)); }

inline V high(V b) { return vshrq_n_u8(b, 4); }

inline bool any(V b) { return vmaxvq_u8(b); }
#else
using V = __m128i;

inline V load(const Byte* p) { return _mm_loadu_si128((const V*)p); }

inline V select16(V table, V index) { return _mm_shuffle_epi8(table, index); }

inline V low(V b) { return _mm_and_si128(b, _mm_set1_epi8(15)); }

inline V high(V b) { return low(_mm_srli_epi16(b, 4)); }

inline bool any(V b) {
  return _mm_movemask_epi8(_mm_cmpeq_epi8(b, _mm_setzero_si128())) != 65535;
}
#endif
struct Parallel {
  V transition[256];
  bool accept[16]{};

  explicit Parallel(const Program& p) {
    if (p.rows.size() > 16) throw rexc::Error{0, "needs <=16 states"};
    for (int b = 0; b < 256; ++b) {
      Byte lanes[16]{};
      for (size_t i = 0; i < p.rows.size(); ++i) {
        lanes[i] = p.edges[i * p.width + p.classes[b]];
        accept[i] = p.rows[i].accept;
      }
      transition[b] = load(lanes);
    }
  }

  bool test(View s) const {
    auto p = (const Byte*)s.data();
    size_t i = 0;
    int state = 0;
    // Each chunk evaluates all possible entry states. Compose the four
    // maps in source order so no prediction or replay is required.
    for (; i + 128 <= s.size(); i += 128) {
      V a = transition[p[i]], b = transition[p[i + 32]],
        c = transition[p[i + 64]], d = transition[p[i + 96]];
      for (int j = 1; j < 32; ++j) {
        a = select16(transition[p[i + j]], a);
        b = select16(transition[p[i + j + 32]], b);
        c = select16(transition[p[i + j + 64]], c);
        d = select16(transition[p[i + j + 96]], d);
      }
      V map = select16(select16(d, c), select16(b, a));
      state = ((const Byte*)&map)[state];
    }
    for (; i < s.size(); ++i) state = ((const Byte*)&transition[p[i]])[state];
    return accept[state];
  }
};

struct Fat {
  std::vector<std::string> words;
  std::vector<unsigned> bucket[16], initial[256];
  Byte lut[2][3][2][16]{};

  explicit Fat(std::vector<std::string> dict) : words(std::move(dict)) {
    if (words.size() > 1000) throw rexc::Error{0, "dictionary too large"};
    for (unsigned i = 0; i < words.size(); ++i) {
      auto& w = words[i];
      if (w.size() < 3) throw rexc::Error{i, "need three bytes"};
      int id = i % 16;
      initial[(Byte)w[0]].push_back(i);
      bucket[id].push_back(i);
      for (int j = 0; j < 3; ++j) {
        lut[id / 8][j][0][w[j] & 15] |= 1 << (id % 8);
        lut[id / 8][j][1][(Byte)w[j] >> 4] |= 1 << (id % 8);
      }
    }
  }

  size_t scalar(View s, size_t pos = 0) const {
    for (; pos < s.size(); ++pos)
      for (auto i : initial[(Byte)s[pos]])
        if (s.substr(pos).starts_with(words[i])) return pos;
    return View::npos;
  }

  size_t find(View s, bool adaptive = true) const {
    int dense = 0;
    size_t pos = 0;
    for (; pos + 18 <= s.size(); pos += 16) {
      V a{}, b{};
      for (int j = 0; j < 3; ++j) {
        auto v = load((const Byte*)s.data() + pos + j);
        auto filter = [&](int half) {
          auto& t = lut[half][j];
          return select16(load(t[0]), low(v)) & select16(load(t[1]), high(v));
        };
        a = j ? a & filter(0) : filter(0);
        b = j ? b & filter(1) : filter(1);
      }
      if (!any(a | b)) {
        dense = 0;
        continue;
      }
      // Repeated nonempty blocks signal saturation. Switch just once.
      if (adaptive && (++dense >= 3 || (words.size() >= 256 && any(a & b))))
        return scalar(s, pos);
      for (int j = 0; j < 16; ++j) {
        unsigned mask = ((const Byte*)&a)[j] + 256 * ((const Byte*)&b)[j];
        for (; mask; mask &= mask - 1)
          for (auto i : bucket[std::countr_zero(mask)])
            if (s.substr(pos + j).starts_with(words[i])) return pos + j;
      }
    }
    return scalar(s, pos);
  }
};
#endif

}  // namespace rexc::experimental::impl

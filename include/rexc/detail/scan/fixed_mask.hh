#pragma once
#include "../engine/run.hh"
#include "scan.hh"

namespace rexc::detail {

struct SparseColumn {
  int ascii = -1;
  size_t column = 0;

  void build(const Program& p) {
    if (!p.straight || p.names.size() != 1 || p.length <= 64 || p.length > limit)
      return;
    size_t col = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b, ++col) {
      auto n = p.code[pc];
      if (n.op != Op::byte) {
        ascii = -1;
        return;
      }
      Bits set = p.sets[n.a];
      set.words[2] = set.words[3] = 0;
      Interval r(set);
      if (r.hi >= 0 && r.lo == r.hi) {
        ascii = r.lo;
        column = col;
      }
    }
  }

  // Every match contains the selected byte or a non-ASCII byte at
  // this column. The original predicates verify each candidate.
  Capture search(const Program& p, View s) const {
    size_t count = s.size() - p.length + 1;
    auto check = [&](size_t i) {
      for (int pc = p.entry; pc; pc = p.code[pc].b)
        if (!p.sets[p.code[pc].a].has(static_cast<unsigned char>(s[i++])))
          return false;
      return true;
    };
    size_t base = 0;
#ifdef REXC_DETAIL_AVX2
    for (; count - base >= 32; base += 32) {
      auto v = _mm256_loadu_si256(
          reinterpret_cast<const __m256i*>(s.data() + base + column));
      unsigned m = _mm256_movemask_epi8(_mm256_or_si256(
          v, _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(ascii)))));
      for (; m; m &= m - 1) {
        auto i = base + std::countr_zero(m);
        if (check(i)) return s.substr(i, p.length);
      }
    }
#elif defined(REXC_DETAIL_NEON)
    for (; count - base >= 16; base += 16) {
      auto v = vld1q_u8(
          reinterpret_cast<const std::uint8_t*>(s.data() + base + column));
      auto ok =
          vorrq_u8(vcgeq_u8(v, vdupq_n_u8(128)), vceqq_u8(v, vdupq_n_u8(ascii)));
      auto m =
          vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(ok), 4)), 0) &
          0x1111111111111111ULL;
      for (; m; m &= m - 1) {
        auto i = base + std::countr_zero(m) / 4;
        if (check(i)) return s.substr(i, p.length);
      }
    }
#endif
    for (; base < count; ++base) {
      auto c = static_cast<unsigned char>(s[base + column]);
      if ((c == ascii || c >= 128) && check(base))
        return s.substr(base, p.length);
    }
    return {};
  }
};

// A bit denotes a prefix that ends here. A fixed-length match with the
// earliest end also has the earliest start. No capture registers are needed.
struct FixedMask {
  using Mask = std::uint64_t;
  Mask masks[256]{};
  Mask accept = 0;
  int ids[64];
  size_t length = 0;

  bool build(const Program& p, auto bytes, int alphabet) {
    if (!p.straight || p.names.size() != 1 || p.code.size() < 4 ||
        p.code.size() > 65 || (alphabet != 128 && alphabet != 256))
      return false;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op != Op::byte) return false;
      auto set = bytes(n.a);
      ids[length] = n.a;
      accept = Mask{1} << length++;
      for (int j = 0; j < alphabet / 64; ++j)
        for (auto word = set.words[j]; word; word &= word - 1)
          masks[j * 64 + std::countr_zero(word)] |= accept;
    }
    return true;
  }

  Capture search(View s, size_t pos) const {
    Mask state = 0;
    for (; pos < s.size(); ++pos) {
      state = ((state << 1) | 1) & masks[static_cast<unsigned char>(s[pos])];
      if (state & accept) return s.substr(pos + 1 - length, length);
    }
    return {};
  }

  static bool ascii_block(const char* p) {
#ifdef REXC_DETAIL_NEON
    auto q = reinterpret_cast<const std::uint8_t*>(p);
    return vmaxvq_u8(vorrq_u8(vld1q_u8(q), vld1q_u8(q + 16))) < 128;
#elif defined(REXC_DETAIL_AVX2)
    return !_mm256_movemask_epi8(
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)));
#elif defined(REXC_DETAIL_SSE2)
    auto q = reinterpret_cast<const __m128i*>(p);
    return !_mm_movemask_epi8(
        _mm_or_si128(_mm_loadu_si128(q), _mm_loadu_si128(q + 1)));
#elif defined(REXC_DETAIL_WASM)
    return !wasm_i8x16_bitmask(
        wasm_v128_or(wasm_v128_load(p), wasm_v128_load(p + 16)));
#else
    for (int i = 0; i < 32; ++i)
      if (p[i] & 128) return false;
    return true;
#endif
  }
};

}  // namespace rexc::detail

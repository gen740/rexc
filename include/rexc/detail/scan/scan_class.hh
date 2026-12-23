#pragma once
#include "../base/util.hh"
#include "scan.hh"

namespace rexc::detail {

// Count X Y* with arbitrary byte classes. Before lane i the previous
// match is active iff the incoming carry is set. X generates a carry,
// Y propagates it, and any other byte stops it. A new match starts
// at X unless an active match can consume that byte as Y.
inline size_t count_runs(View s, const Bits& first, const Bits& repeat) {
  size_t total = 0, i = 0;
  bool active = false;
  if (&first == &repeat) {
    for (; s.size() - i >= 32; i += 32) {
      auto bits = ByteMask{first}.mask(s.data() + i);
      total += base::popcount(bits & ~((bits << 1) | active));
      active = bits >> 31;
    }
  } else {
    for (; s.size() - i >= 32; i += 32) {
      auto x = ByteMask{first}.mask(s.data() + i);
      auto y = ByteMask{repeat}.mask(s.data() + i);
      auto sum = uint64_t(x) + (x | y) + active;
      total += base::popcount(x & ~(y & unsigned(sum)));
      active = sum >> 32;
    }
  }
  for (; i < s.size(); ++i) {
    auto c = static_cast<unsigned char>(s[i]);
    bool head = first.has(c), extend = active && repeat.has(c);
    total += head && !extend;
    active = head || extend;
  }
  return total;
}

// Recognize a required leading byte followed by one repeated ASCII class.
// For each low nibble, encode the accepted high nibbles as an 8-bit mask.
// The upper half of the high-nibble table is zero to reject non-ASCII.
struct ClassRun {
  int head = -1, tail = -1;
  uint8_t masks[16]{};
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

#ifdef REXC_DETAIL_NEON
  static constexpr bool simd = true;

  bool vector_test(View s) const {
    const auto* data = reinterpret_cast<const uint8_t*>(s.data());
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
#elif defined(REXC_DETAIL_SSSE3) || defined(REXC_DETAIL_WASM)
  static constexpr bool simd = true;

  template <bool fixed = false>
  bool vector_test(View s) const {
    const auto* data = s.data();
    const auto* end = data + s.size();
    const uint8_t bits[16] = {1, 2, 4, 8, 16, 32, 64, 128};
#ifdef REXC_DETAIL_WASM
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
#if defined(REXC_DETAIL_AVX2)
  // A set bit marks a non-ASCII byte or a lane outside the mask.
  // Standalone predicates store the complement of the accepted ASCII set.
  __m256i outside(const char* ptr) const {
    auto table = _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(masks)));
    auto bits = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(1, 2, 4, 8, 16, 32, 64, -128, 0, 0, 0, 0, 0, 0, 0, 0));
    auto m = _mm256_set1_epi8(15);
    auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(ptr));
    // VPSHUFB indexes by low nibble and zeros high-bit lanes.
    auto lo = _mm256_shuffle_epi8(table, x);
    auto hi =
        _mm256_shuffle_epi8(bits, _mm256_and_si256(_mm256_srli_epi16(x, 4), m));
    return _mm256_cmpeq_epi8(_mm256_and_si256(lo, hi), _mm256_setzero_si256());
  }
#endif

  // Skip only complete blocks covered by the nibble masks. The caller
  // handles the first mixed block and any short tail.
  size_t skip_blocks([[maybe_unused]] View s, size_t start) const {
#ifdef REXC_DETAIL_NEON
    while (start < s.size() && s.size() - start >= 64) {
      auto ptr = reinterpret_cast<const uint8_t*>(s.data() + start);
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
#elif defined(REXC_DETAIL_AVX2)
    while (s.size() - start >= 64) {
      auto p = s.data() + start;
      if (_mm256_movemask_epi8(_mm256_or_si256(outside(p), outside(p + 32))))
        break;
      start += 64;
    }
#endif
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_WASM) || \
    defined(REXC_DETAIL_SSSE3)
    while (s.size() - start >= 16 && vector_test(s.substr(start, 16)))
      start += 16;
#endif
    return start;
  }

  constexpr size_t locate(const auto& p, View s, size_t start) const {
    if (!__builtin_is_constant_evaluated() && starts.a >= 0)
      return starts.next(s, start);
#if defined(REXC_DETAIL_AVX2)
    if (!__builtin_is_constant_evaluated() && start < s.size() &&
        s.size() >= 32) {
      for (;;) {
        // Overlap the last load and mask off previously consumed lanes.
        auto base = base::min(start, s.size() - 32);
        unsigned candidates = _mm256_movemask_epi8(outside(s.data() + base));
        candidates &= ~0u << (start - base);
        // Non-ASCII lanes also reach this check.
        while (candidates) {
          size_t i = base + base::countr_zero(candidates);
          if (p.sets[tail].has(static_cast<unsigned char>(s[i]))) return i;
          candidates &= candidates - 1;
        }
        start = base + 32;
        if (start == s.size()) return View::npos;
      }
    }
#endif
#ifdef REXC_DETAIL_NEON
    // Frozen classes already fold the lookup tables into the short loop.
    if (!__builtin_is_constant_evaluated() &&
        base::is_same_v<base::remove_cvref_t<decltype(p)>, Program>)
      start = skip_blocks(s, start);
#endif
    while (start < s.size()) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_WASM) || \
    defined(REXC_DETAIL_SSSE3)
      if (!__builtin_is_constant_evaluated() && s.size() - start >= 16 &&
          vector_test(s.substr(start, 16))) {
        start += 16;
        continue;
      }
#endif
      auto end = start + base::min<size_t>(16, s.size() - start);
      for (; start < end; ++start)
        if (p.sets[tail].has(static_cast<unsigned char>(s[start]))) return start;
    }
    return View::npos;
  }

  constexpr bool test(const auto& p, View s) const {
    if (s.empty() || !p.sets[head].has(static_cast<unsigned char>(s.front())))
      return false;
    s.remove_prefix(1);
#ifdef REXC_DETAIL_NEON
    if (!__builtin_is_constant_evaluated() && s.size() >= 8)
      return vector_test(s);
#elif defined(REXC_DETAIL_SSSE3) || defined(REXC_DETAIL_WASM)
    if (!__builtin_is_constant_evaluated() && s.size() >= 16)
      return vector_test<
          !base::is_same_v<base::remove_cvref_t<decltype(p)>, Program> >(s);
#endif
    for (unsigned char c : s)
      if (!p.sets[tail].has(c)) return false;
    return true;
  }
};

}  // namespace rexc::detail

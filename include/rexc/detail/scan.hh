#pragma once
#include <algorithm>
#include <bit>
#include <type_traits>

#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
#include <arm_neon.h>
#define REXC_NEON_SCAN
#elif defined(__wasm_simd128__) && !defined(REXC_DISABLE_SIMD)
#include <wasm_simd128.h>
#define REXC_WASM_SCAN
#elif defined(__SSSE3__) && !defined(REXC_DISABLE_SIMD)
#include <tmmintrin.h>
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

struct Filter {
  int byte = -1;
  size_t offset = 0;

  // Return possible match starts, never reading beyond the last full window.
  constexpr size_t next(View s, size_t start, size_t last) const {
    if (byte < 0 || start > last) return start;
    const auto end = last + offset + 1;
    auto hit = s.substr(0, end).find(static_cast<char>(byte), start + offset);
    return hit == View::npos ? View::npos : hit - offset;
  }
};

constexpr Filter fixed_filter(const auto& p) {
  size_t pos = 0;
  for (int pc = p.entry; pc; pc = p.code[pc].b) {
    auto n = p.code[pc];
    if (n.op != Op::byte) continue;
    Interval range(p.sets[n.a]);
    if (range.lo == range.hi) return {range.lo, pos};
    ++pos;
  }
  return {};
}

// Recognize a required leading byte followed by one repeated ASCII class.
// For each low nibble, encode the accepted high nibbles as an 8-bit mask.
// The upper half of the high-nibble table is zero to reject non-ASCII.
struct ClassRun {
  int head = -1, tail = -1;
  std::uint8_t masks[16]{};

  ClassRun() = default;

  constexpr explicit ClassRun(const auto& p) {
    auto first = p.code[p.entry];
    if (first.op != Op::byte) return;
    if (!first.b) {
      // For a standalone class the mask marks rejected bytes, so an
      // all-valid vector can be skipped. Non-ASCII blocks are rechecked.
      tail = first.a;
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
    auto valid = [&](const char* p) {
      auto v = load(p);
      auto lo = _mm_and_si128(v, _mm_set1_epi8(15));
      auto hi = _mm_and_si128(_mm_srli_epi16(v, 4), _mm_set1_epi8(15));
      auto ok = _mm_and_si128(_mm_shuffle_epi8(load(masks), lo),
                              _mm_shuffle_epi8(load(bits), hi));
      return !_mm_movemask_epi8(_mm_cmpeq_epi8(ok, _mm_setzero_si128()));
    };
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
    if (!std::is_constant_evaluated() && s.size() >= 16) return vector_test(s);
#endif
    for (unsigned char c : s)
      if (!p.sets[tail].has(c)) return false;
    return true;
  }
};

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

  Alternatives() = default;

  constexpr explicit Alternatives(const auto& p) {
    if (p.names.size() != 1 || p.code[p.entry].op != Op::alt ||
        !collect(p, p.entry))
      count = 0;
    if (count && !common) {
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
        size_t offset = 0;
        for (int i = 0; i < count; ++i) {
          View token(bytes + offset, lengths[i]);
          if (text.substr(start).starts_with(token)) {
            if (!extended) return text.substr(start, token.size());
            auto end = start + token.size();
            while (end < text.size() &&
                   trailing.has(static_cast<unsigned char>(text[end])))
              ++end;
            if (end > start + token.size())
              return text.substr(start, end - start);
          }
          offset += lengths[i];
        }
      }
    }
    return {};
  }

  constexpr View search(View text, size_t start) const {
    if (!common) return by_first(text, start);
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

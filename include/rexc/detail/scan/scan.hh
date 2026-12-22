#pragma once
#include <algorithm>
#include <bit>
#include <optional>
#include <type_traits>

#include "../compiler/program.hh"
#include "simd.hh"

namespace rexc::detail {

#ifdef REXC_DETAIL_NEON
// Comparison lanes are either all bits set or zero. Packing four bits
// per lane makes the zero mask return the packet width (16).
inline size_t first_true_lane(uint8x16_t lanes) {
  auto packed = vshrn_n_u16(vreinterpretq_u16_u8(lanes), 4);
  return std::countr_zero(vget_lane_u64(vreinterpret_u64_u8(packed), 0)) / 4;
}
#endif

// A capture-free byte plan has exactly one scan operation. A general
// plan needs the regular verifier and may produce empty matches.
enum class ScanKind : unsigned char {
  general,
  plain,
  pair,
  triple,
  frequent_triple,
  folded_triple,
  byte_class,
  counted,
  optional_run,
  run,
  choices,
  keyed,
  ending,
  context,
  fixed_tail,
  masked,
  fields,
  edge
};

constexpr bool is_triple(ScanKind kind) {
  return kind == ScanKind::triple || kind == ScanKind::frequent_triple ||
         kind == ScanKind::folded_triple;
}

// Return a necessary key only when all members agree after setting bit 5.
// A verifier still checks the original predicate, including punctuation.
constexpr int folded_key(const Bits& set) {
  int value = -1;
  for (int i = 0; i < 4; ++i)
    for (auto w = set.words[i]; w; w &= w - 1) {
      int c = (64 * i + std::countr_zero(w)) | 32;
      if (value >= 0 && value != c) return -1;
      value = c;
    }
  return value;
}

// Scan two ordered alternatives with a shared final byte displacement.
// The first and last bytes are required, an optional middle byte makes
// a triple. On a miss leave pos at the first unexamined scalar lane.
template <size_t Gap, bool Triple, bool Fold>
inline size_t scan_two_keys([[maybe_unused]] View s,
                            [[maybe_unused]] size_t& pos,
                            [[maybe_unused]] auto key,
                            [[maybe_unused]] unsigned gap = Gap) {
  static_assert(!Triple || Gap == 2);
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
  constexpr unsigned char fold = Fold ? 32 : 0;
  auto block = [&](const char* p) {
#ifdef REXC_DETAIL_NEON
    auto equal = [&](int arm, int column) {
      auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + column));
      return vceqq_u8(vorrq_u8(v, vdupq_n_u8(fold)),
                      vdupq_n_u8(key(arm, column)));
    };
#else
    auto equal = [&](int arm, int column) {
      auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + column));
      return _mm256_cmpeq_epi8(_mm256_or_si256(v, _mm256_set1_epi8(char(fold))),
                               _mm256_set1_epi8(char(key(arm, column))));
    };
#endif
    auto match = [&](int arm) {
      auto bits = equal(arm, 0) & equal(arm, gap);
      if constexpr (Triple) bits &= equal(arm, 1);
      return bits;
    };
    return match(0) | match(1);
  };
#ifdef REXC_DETAIL_NEON
  for (; s.size() - pos >= 32 + gap; pos += 32) {
    auto p = s.data() + pos;
    auto a = block(p), b = block(p + 16);
    if (vmaxvq_u8(vorrq_u8(a, b))) {
      auto bits = [](uint8x16_t v) {
        return vget_lane_u64(
            vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0);
      };
      auto lo = bits(a);
      return pos + (lo ? std::countr_zero(lo) / 4
                       : 16 + std::countr_zero(bits(b)) / 4);
    }
  }
#else
  for (; s.size() - pos >= 64 + gap; pos += 64) {
    auto p = s.data() + pos;
    auto a = block(p), b = block(p + 32);
    if (_mm256_movemask_epi8(_mm256_or_si256(a, b))) {
      auto bits = unsigned(_mm256_movemask_epi8(a)) |
                  (std::uint64_t(unsigned(_mm256_movemask_epi8(b))) << 32);
      return pos + std::countr_zero(bits);
    }
  }
  if (s.size() - pos >= 32 + gap) {
    auto bits = unsigned(_mm256_movemask_epi8(block(s.data() + pos)));
    if (bits) return pos + std::countr_zero(bits);
    pos += 32;
  }
#endif
#endif
  return View::npos;
}

// A common delimiter or a frequent three-byte prefix can make almost every
// record a candidate. Couple each initial to a distant letter or digit from
// the same branch. The verifier decides between branches in source order.
struct DistantKeys {
  unsigned char initial[2]{}, later[2]{}, gap = 0;

  constexpr void observe(size_t i, unsigned char x, unsigned char y) {
    if (!i) {
      initial[0] = x;
      initial[1] = y;
    } else if (i >= 4 && i <= UINT8_MAX && word(x) && word(y)) {
      later[0] = x;
      later[1] = y;
      gap = static_cast<unsigned char>(i);
    }
  }

  size_t next(View s, size_t pos) const {
    if (pos >= s.size()) return View::npos;
    auto hit = scan_two_keys<0, false, false>(
        s, pos, [&](int i, int j) { return j ? later[i] : initial[i]; }, gap);
    if (hit != View::npos) return hit;
    for (; s.size() - pos > gap; ++pos)
      for (int i = 0; i < 2; ++i)
        if (static_cast<unsigned char>(s[pos]) == initial[i] &&
            static_cast<unsigned char>(s[pos + gap]) == later[i])
          return pos;
    return View::npos;
  }
};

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

// Collapse adjacent copies of a byte predicate and its optional tail.
// A caller may consume the longest such run only after proving that
// the following delimiter cannot be part of it.
struct ClassRepeat {
  int set = -1, next = 0;
  size_t minimum = 0, maximum = 0;

  constexpr ClassRepeat(const auto& p, int pc) {
    if (p.code[pc].op != Op::byte) return;
    set = p.code[pc].a;
    while (p.code[pc].op == Op::byte && p.code[pc].a == set) {
      ++minimum;
      pc = p.code[pc].b;
    }
    maximum = minimum;
    while (p.code[pc].op == Op::alt || p.code[pc].op == Op::lazy) {
      auto n = p.code[pc], body = p.code[n.a];
      if (body.op != Op::byte || body.a != set) break;
      if (body.b == pc) {
        maximum = View::npos;
        pc = n.b;
        break;
      }
      if (body.b != n.b) break;
      ++maximum;
      pc = n.b;
    }
    next = pc;
  }
};

// The same bitmap lookup serves byte counts and run boundaries. Each
// input byte selects a bitmap row (c >> 3) and a bit in that row.
struct ByteMask {
  const Bits& set;

#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2) || \
    defined(REXC_DETAIL_WASM)
  alignas(16) static constexpr unsigned char flags[16] = {
      1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
#endif

#ifdef REXC_DETAIL_NEON
  uint8x16_t lanes(const char* p) const {
    auto table = reinterpret_cast<const unsigned char*>(set.words);
    auto v = vld1q_u8(reinterpret_cast<const uint8_t*>(p));
    auto row = vqtbl2q_u8(vld1q_u8_x2(table), vshrq_n_u8(v, 3));
    auto bit = vqtbl1q_u8(vld1q_u8(flags), vandq_u8(v, vdupq_n_u8(7)));
    return vtstq_u8(row, bit);
  }

  // Weight each boolean byte by its bit position and sum groups of eight.
  static std::uint64_t pack(uint8x16_t a, uint8x16_t b, uint8x16_t c,
                            uint8x16_t d) {
    auto weights = vld1q_u8(flags);
    auto pair = [&](uint8x16_t x, uint8x16_t y) {
      return vpaddq_u8(vandq_u8(x, weights), vandq_u8(y, weights));
    };
    auto x = vpaddq_u8(pair(a, b), pair(c, d));
    return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(x, x)), 0);
  }

  static unsigned pack(uint8x16_t first, uint8x16_t second) {
    return unsigned(pack(first, second, first, second));
  }
#elif defined(REXC_DETAIL_WASM)
  unsigned lanes(const char* p) const {
    auto table = reinterpret_cast<const unsigned char*>(set.words);
    auto lo = wasm_v128_load(table), hi = wasm_v128_load(table + 16);
    auto v = wasm_v128_load(p);
    auto idx = wasm_u8x16_shr(v, 3);
    auto row = wasm_v128_or(
        wasm_i8x16_swizzle(lo, idx),
        wasm_i8x16_swizzle(hi, wasm_i8x16_sub(idx, wasm_i8x16_splat(16))));
    auto bit = wasm_i8x16_swizzle(wasm_v128_load(flags),
                                  wasm_v128_and(v, wasm_i8x16_splat(7)));
    auto hit = wasm_i8x16_ne(wasm_v128_and(row, bit), wasm_i8x16_splat(0));
    return wasm_i8x16_bitmask(hit);
  }
#endif

  size_t run_start(View text, size_t i, size_t lo) const {
    while (i > lo && set.has(static_cast<unsigned char>(text[i - 1]))) {
      if (i - lo < 32) {
        --i;
      } else {
        // A one-byte run needs no mask. Keep the whole packet available
        // for longer runs, including one that begins exactly at lo.
        if (!set.has(static_cast<unsigned char>(text[i - 2]))) return i - 1;
        auto bits = mask(text.data() + i - 32);
        i -= std::countl_one(bits);
        if (bits != ~0u) break;
      }
    }
    return i;
  }

  constexpr size_t run_end(View s, size_t pos, size_t stop) const {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2) || \
    defined(REXC_DETAIL_WASM)
    if (!std::is_constant_evaluated()) {
#ifdef REXC_DETAIL_NEON
      while (stop - pos >= 64) {
        const auto* p = s.data() + pos;
        auto lo = vandq_u8(lanes(p), lanes(p + 16));
        auto hi = vandq_u8(lanes(p + 32), lanes(p + 48));
        if (!vminvq_u8(vandq_u8(lo, hi))) break;
        pos += 64;
      }
#elif defined(REXC_DETAIL_AVX2)
      // Test both packets before extracting the first rejected lane.
      while (stop - pos >= 64) {
        const auto* p = s.data() + pos;
        auto first = mask(p);
        auto second = mask(p + 32);
        if (~(first & second))
          return pos + (~first ? std::countr_one(first)
                               : 32 + std::countr_one(second));
        pos += 64;
      }
#endif
      while (stop - pos >= 32) {
        auto bits = mask(s.data() + pos);
        if (~bits) return pos + std::countr_one(bits);
        pos += 32;
      }
    }
#endif
    while (pos < stop && set.has(static_cast<unsigned char>(s[pos]))) ++pos;
    return pos;
  }

  static unsigned equal(const char* p, int key) {
#ifdef REXC_DETAIL_NEON
    auto cmp = [&](const char* q) {
      return vceqq_u8(vld1q_u8(reinterpret_cast<const std::uint8_t*>(q)),
                      vdupq_n_u8(key));
    };
    return pack(cmp(p), cmp(p + 16));
#elif defined(REXC_DETAIL_AVX2)
    auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    return unsigned(
        _mm256_movemask_epi8(_mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(key)))));
#else
    unsigned bits = 0;
    for (int i = 0; i < 32; ++i) bits |= unsigned(p[i] == char(key)) << i;
    return bits;
#endif
  }

  unsigned mask(const char* p) const {
#ifdef REXC_DETAIL_NEON
    return pack(lanes(p), lanes(p + 16));
#elif defined(REXC_DETAIL_AVX2)
    auto load = [](const unsigned char* ptr) {
      return _mm256_broadcastsi128_si256(
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr)));
    };
    auto table = reinterpret_cast<const unsigned char*>(set.words);
    auto lo = load(table), hi = load(table + 16), bits = load(flags);
    auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    auto idx = _mm256_and_si256(_mm256_srli_epi16(v, 3), _mm256_set1_epi8(15));
    auto row = _mm256_blendv_epi8(_mm256_shuffle_epi8(lo, idx),
                                  _mm256_shuffle_epi8(hi, idx), v);
    auto bit =
        _mm256_shuffle_epi8(bits, _mm256_and_si256(v, _mm256_set1_epi8(7)));
    auto miss =
        _mm256_cmpeq_epi8(_mm256_and_si256(row, bit), _mm256_setzero_si256());
    return ~unsigned(_mm256_movemask_epi8(miss));
#elif defined(REXC_DETAIL_WASM)
    return lanes(p) | (lanes(p + 16) << 16);
#else
    unsigned bits = 0;
    for (int i = 0; i < 32; ++i)
      bits |= unsigned(set.has(static_cast<unsigned char>(p[i]))) << i;
    return bits;
#endif
  }
};

// A preferred sequence of identical predicates and greedy single-byte
// loops followed by an unconditional empty alternative. The loops can
// divide the run in many ways, but the winning endpoint is maximal.
// Captures, lazy edges, assertions and different predicates must fall back.
struct OptionalRun {
  int set = -1;
  unsigned minimum = 0;
  unsigned maximum = 0;

  constexpr OptionalRun() = default;

  constexpr explicit OptionalRun(const auto& p) {
    if (p.names.size() != 1 || p.code.empty()) return;
    auto choice = p.code[p.entry];
    if (choice.op != Op::alt || choice.b || choice.a >= p.entry) return;
    int id = -1;
    unsigned width = 0, extra = 0;
    bool unbounded = false;
    for (int pc = choice.a; pc;) {
      auto n = p.code[pc];
      if (n.b >= pc) return;
      if (n.op == Op::alt) {
        auto body = p.code[n.a];
        if (body.op != Op::byte) return;
        if (body.b == pc)
          unbounded = true;
        else if (body.b == n.b)
          ++extra;
        else
          return;
        n.a = body.a;
      } else if (n.op == Op::byte) {
        ++width;
      } else {
        return;
      }
      if (id >= 0 && id != n.a) return;
      id = n.a;
      pc = n.b;
    }
    if (!width) return;
    set = id;
    minimum = width;
    maximum = unbounded ? 0 : width + extra;
  }

  // A short run yields one empty match per byte, including its delimiter.
  // Remember that entire interval instead of examining each suffix anew.
  constexpr View next(View s, size_t pos, const Bits& members,
                      size_t& resume) const {
    if (pos < resume || s.size() - pos < minimum) return s.substr(pos, 0);
    size_t stop = s.size();
    if (maximum && stop - pos > maximum) stop = pos + maximum;
    auto end = ByteMask{members}.run_end(s, pos, stop);
    if (end - pos >= minimum) return s.substr(pos, end - pos);
    resume = end + 1;
    return s.substr(pos, 0);
  }

  constexpr size_t count(View s, const Bits& members) const {
    size_t total = 1;  // The terminal empty match.
    size_t pos = 0;
    while (s.size() - pos >= minimum) {
      size_t resume = 0;
      auto hit = next(s, pos, members, resume);
      if (hit.empty()) {
        total += resume - pos;
        pos = resume;
      } else {
        ++total;
        pos += hit.size();
      }
    }
    return total + (s.size() - pos);
  }
};

// Each bit in a byte class determines one independent match.
constexpr size_t count_bytes(View text, const Bits& set) {
  size_t total = 0, i = 0;
  if (!std::is_constant_evaluated()) {
#ifdef REXC_DETAIL_NEON
    for (; text.size() - i >= 16; i += 16)
      total += vaddvq_u8(vshrq_n_u8(ByteMask{set}.lanes(text.data() + i), 7));
#elif defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_WASM)
    for (; text.size() - i >= 32; i += 32)
      total += std::popcount(ByteMask{set}.mask(text.data() + i));
#endif
  }
  for (; i < text.size(); ++i)
    total += set.has(static_cast<unsigned char>(text[i]));
  return total;
}

// When the minimum exceeds a packet, a qualifying run must cross a
// packet boundary. Interior runs can be discarded without enumeration.
inline size_t count_wide_runs(View text, const Bits& set, size_t minimum) {
  size_t total = 0, i = 0, run = 0;
  for (; text.size() - i >= 32; i += 32) {
    auto mask = ByteMask{set}.mask(text.data() + i);
    run += std::countr_one(mask);
    if (mask != UINT32_MAX) {
      total += run >= minimum;
      run = std::countl_one(mask);
    }
  }
  for (; i < text.size(); ++i) {
    if (set.has(static_cast<unsigned char>(text[i]))) {
      ++run;
    } else {
      total += run >= minimum;
      run = 0;
    }
  }
  return total + (run >= minimum);
}

// Count each maximal run at its first qualifying byte (2 <= n <= 32).
// A 32-bit carry keeps the preceding n bytes across packet boundaries.
inline size_t count_long_runs(View text, const Bits& set, unsigned n) {
  size_t total = 0, i = 0;
  unsigned carry = 0;
  for (; text.size() - i >= 32; i += 32) {
    auto mask = ByteMask{set}.mask(text.data() + i);
    auto window = (std::uint64_t(mask) << 32) | carry;
    auto ends = window;
    // Split an n-byte window into overlapping halves until each bit
    // represents the intersection of n consecutive byte predicates.
    for (unsigned len = n; len > 1; len -= len / 2) ends &= ends << (len / 2);
    total += std::popcount((ends & ~(window << n)) >> 32);
    carry = mask;
  }
  size_t run = std::countl_one(carry);
  for (; i < text.size(); ++i) {
    run = set.has(static_cast<unsigned char>(text[i])) ? run + 1 : 0;
    total += run == n;
  }
  return total;
}

// Retain the lane masks until a whole block has been tested. Sparse
// scans can resume at a block boundary. Repeated tail searches need
// the exact position, so resolve it from the same loads.
#ifdef REXC_DETAIL_NEON
template <bool Exact = false>
[[gnu::always_inline]] inline size_t scan_byte_blocks(View s, size_t i,
                                                      uint8x16_t needle) {
  for (; s.size() - i >= 128; i += 128) {
    auto p = reinterpret_cast<const std::uint8_t*>(s.data() + i);
    auto match = [&](int k) { return vceqq_u8(vld1q_u8(p + k), needle); };
    auto a = match(0), b = match(16), c = match(32), d = match(48);
    auto e = match(64), f = match(80), g = match(96), h = match(112);
    auto lo = (a | b) | (c | d), hi = (e | f) | (g | h);
    if (!vmaxvq_u8(lo | hi)) continue;
    if constexpr (!Exact) return i;
    auto mask = ByteMask::pack(a, b, c, d);
    if (mask) return i + std::countr_zero(mask);
    return i + 64 + std::countr_zero(ByteMask::pack(e, f, g, h));
  }
  if constexpr (Exact) return s.find(char(vgetq_lane_u8(needle, 0)), i);
  return i;
}

[[gnu::always_inline]]
#endif
constexpr size_t sparse_byte(View s, size_t i, char byte) {
#ifdef REXC_DETAIL_NEON
  if (!std::is_constant_evaluated() && i < s.size()) {
    auto needle = vdupq_n_u8(byte);
    // Overlap the first block to align the steady-state loads without
    // reading before the caller's starting offset.
    if (s.size() - i >= 4096) {
      auto offset = reinterpret_cast<std::uintptr_t>(s.data() + i) & 63;
      if (offset) {
        if (scan_byte_blocks(s.substr(0, i + 128), i, needle) == i)
          return s.find(byte, i);
        i += 128 - offset;
      }
    }
    const auto first = i;
    i = scan_byte_blocks(s, i, needle);
    if (i == s.size()) return View::npos;
    // An overlapping last block stays inside the range already scanned.
    if (i > first && s.size() - i < 128 &&
        scan_byte_blocks(s, s.size() - 128, needle) == s.size())
      return View::npos;
    if (s.size() - i == 1) return s[i] == byte ? i : View::npos;
  }
#endif
  return s.find(byte, i);
}

// The caller supplies a complete block. Return the number of bytes that
// can be skipped before any requested byte, from either end of the block.
struct ByteBlock {
#ifdef REXC_DETAIL_AVX2
  static constexpr size_t width = 32;
#elif defined(REXC_DETAIL_NEON)
  static constexpr size_t width = 16;
#else
  static constexpr size_t width = 8;
#endif

  template <bool Back, class... Bytes>
  static size_t skip(const char* p, Bytes... bytes) {
#ifdef REXC_DETAIL_AVX2
    auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    auto eq = [&](int b) {
      return _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(b)));
    };
    auto mask = unsigned(_mm256_movemask_epi8((eq(bytes) | ...)));
    return Back ? std::countl_zero(mask) : std::countr_zero(mask);
#elif defined(REXC_DETAIL_NEON)
    auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(p));
    auto eq = [&](int b) { return vceqq_u8(v, vdupq_n_u8(b)); };
    auto pairs = vreinterpretq_u16_u8((eq(bytes) | ...));
    auto mask = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(pairs, 4)), 0);
    return (Back ? std::countl_zero(mask) : std::countr_zero(mask)) / 4;
#else
    for (size_t i = 0; i < width; ++i) {
      auto c = static_cast<unsigned char>(p[Back ? width - 1 - i : i]);
      if (((c == bytes) || ...)) return i;
    }
    return width;
#endif
  }
};

// With a gap, both bytes must match at their respective offsets. Without
// a gap, either byte starts a candidate. The caller bounds both loads.
template <bool Either, bool Fold = false>
inline size_t scan_pair(View s, size_t i, size_t last, int a, int b,
                        size_t gap = 0) {
  const char x = char(a), y = char(b);
  constexpr int bit = Fold ? 32 : 0;
#ifdef REXC_DETAIL_NEON
  auto load = [](const std::uint8_t* p) {
    return vorrq_u8(vld1q_u8(p), vdupq_n_u8(Fold ? 32 : 0));
  };
#elif defined(REXC_DETAIL_SSSE3)
  auto load = [](const char* p) {
    return _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)),
                        _mm_set1_epi8(Fold ? 32 : 0));
  };
#ifdef REXC_DETAIL_AVX2
  auto wide = [](const char* p) {
    return _mm256_or_si256(
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)),
        _mm256_set1_epi8(Fold ? 32 : 0));
  };
#endif
#elif defined(REXC_DETAIL_WASM)
  auto load = [](const char* p) {
    return wasm_v128_or(wasm_v128_load(p), wasm_i8x16_splat(Fold ? 32 : 0));
  };
#endif
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
#if defined(REXC_DETAIL_NEON)
  {
    // Reduce four independent blocks together on long candidate-free spans.
    // Retain all four masks to recover the first surviving lane.
    auto mask = [&](const std::uint8_t* ptr) {
      auto lo = vceqq_u8(load(ptr), vdupq_n_u8(a));
      auto hi = vceqq_u8(load(ptr + gap), vdupq_n_u8(b));
      return Either ? vorrq_u8(lo, hi) : vandq_u8(lo, hi);
    };
    for (; i <= last && last - i >= 63; i += 64) {
      auto ptr = reinterpret_cast<const std::uint8_t*>(s.data() + i);
      auto a0 = mask(ptr), a1 = mask(ptr + 16), a2 = mask(ptr + 32),
           a3 = mask(ptr + 48);
      auto lo = vorrq_u8(a0, a1), hi = vorrq_u8(a2, a3);
      if (vmaxvq_u8(vorrq_u8(lo, hi))) {
        auto lanes = [](uint8x16_t v) {
          return vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0);
        };
        if (auto bits = lanes(a0)) return i + std::countr_zero(bits) / 4;
        if (auto bits = lanes(a1)) return i + 16 + std::countr_zero(bits) / 4;
        if (auto bits = lanes(a2)) return i + 32 + std::countr_zero(bits) / 4;
        return i + 48 + std::countr_zero(lanes(a3)) / 4;
      }
    }
  }
#elif defined(REXC_DETAIL_AVX2)
  {
    auto mask = [&](const char* ptr) {
      auto lo = _mm256_cmpeq_epi8(wide(ptr), _mm256_set1_epi8(x));
      auto hi = _mm256_cmpeq_epi8(wide(ptr + gap), _mm256_set1_epi8(y));
      return Either ? _mm256_or_si256(lo, hi) : _mm256_and_si256(lo, hi);
    };
    if constexpr (!Either) {
      // A pair of streams shares cache lines. Prefetch once for the
      // full group of four blocks, then reduce before extracting lanes.
      for (; i <= last && last - i >= 127; i += 128) {
        auto p = s.data() + i;
        if (last - i >= 4096) _mm_prefetch(p + 4096, _MM_HINT_T0);
        auto a0 = mask(p), a1 = mask(p + 32), a2 = mask(p + 64),
             a3 = mask(p + 96);
        auto lo = _mm256_or_si256(a0, a1), hi = _mm256_or_si256(a2, a3);
        if (!_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) continue;
        if (auto bits = unsigned(_mm256_movemask_epi8(a0)))
          return i + std::countr_zero(bits);
        if (auto bits = unsigned(_mm256_movemask_epi8(a1)))
          return i + 32 + std::countr_zero(bits);
        if (auto bits = unsigned(_mm256_movemask_epi8(a2)))
          return i + 64 + std::countr_zero(bits);
        return i + 96 + std::countr_zero(unsigned(_mm256_movemask_epi8(a3)));
      }
    }
    for (; i <= last && last - i >= 63; i += 64) {
      auto lo = mask(s.data() + i), hi = mask(s.data() + i + 32);
      if (_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) {
        auto bits = unsigned(_mm256_movemask_epi8(lo)) |
                    (std::uint64_t(unsigned(_mm256_movemask_epi8(hi))) << 32);
        return i + std::countr_zero(bits);
      }
    }
  }
  for (; i <= last && last - i >= 31; i += 32) {
    const char* ptr = s.data() + i;
    auto lo = _mm256_cmpeq_epi8(wide(ptr), _mm256_set1_epi8(x));
    auto hi = _mm256_cmpeq_epi8(wide(ptr + gap), _mm256_set1_epi8(y));
    unsigned bits = _mm256_movemask_epi8(Either ? _mm256_or_si256(lo, hi)
                                                : _mm256_and_si256(lo, hi));
    if (bits) return i + std::countr_zero(bits);
  }
#endif
  for (; i <= last && last - i >= 15; i += 16) {
    const char* ptr = s.data() + i;
#ifdef REXC_DETAIL_NEON
    auto lo = vceqq_u8(load((const uint8_t*)ptr), vdupq_n_u8(a));
    auto hi = vceqq_u8(load((const uint8_t*)ptr + gap), vdupq_n_u8(b));
    auto mask = Either ? vorrq_u8(lo, hi) : vandq_u8(lo, hi);
    auto bits = vget_lane_u64(
        vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(mask), 4)), 0);
    if (bits) return i + std::countr_zero(bits) / 4;
#elif defined(REXC_DETAIL_WASM)
    auto lo = wasm_i8x16_eq(load(ptr), wasm_i8x16_splat(x));
    auto hi = wasm_i8x16_eq(load(ptr + gap), wasm_i8x16_splat(y));
    auto bits = wasm_i8x16_bitmask(Either ? wasm_v128_or(lo, hi)
                                          : wasm_v128_and(lo, hi));
    if (bits) return i + std::countr_zero(bits);
#else
    auto lo = _mm_cmpeq_epi8(load(ptr), _mm_set1_epi8(x));
    auto hi = _mm_cmpeq_epi8(load(ptr + gap), _mm_set1_epi8(y));
    unsigned bits =
        _mm_movemask_epi8(Either ? _mm_or_si128(lo, hi) : _mm_and_si128(lo, hi));
    if (bits) return i + std::countr_zero(bits);
#endif
  }
#endif
  for (; i <= last; ++i)
    if (Either ? (s[i] == x || s[i] == y)
               : (char(s[i] | bit) == x && char(s[i + gap] | bit) == y))
      return i;
  return View::npos;
}

#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
// Reduce exact masks for 32..96 candidate positions. Overlap the
// final load and merge duplicate lanes before testing uniqueness.
// npos denotes a miss. Multiple hits require normal iteration.
inline std::optional<size_t> unique_lane(size_t count, auto mask) {
  const auto last = count - 32;
  std::uint64_t hits = mask(0);
  if (last <= 32) {
    hits |= std::uint64_t(mask(last)) << last;
  } else {
    hits |= std::uint64_t(mask(32)) << 32;
    unsigned tail = mask(last) >> (64 - last);
    if (tail) {
      if (hits || (tail & (tail - 1))) return {};
      return 64 + std::countr_zero(tail);
    }
  }
  if (!hits) return View::npos;
  if (hits & (hits - 1)) return {};
  return std::countr_zero(hits);
}
#endif

struct Starts {
  int a = -1, b = -1;

  constexpr Starts() = default;

  constexpr explicit Starts(Bits set) {
    for (int k = 0; k < 4; ++k) {
      for (auto w = set.words[k]; w; w &= w - 1) {
        int byte = k * 64 + std::countr_zero(w);
        if (a < 0)
          a = byte;
        else if (b < 0)
          b = byte;
        else {
          a = b = -1;
          return;
        }
      }
    }
  }

  size_t next(View s, size_t i) const {
    if (i >= s.size()) return View::npos;
    return b < 0 ? sparse_byte(s, i, char(a))
                 : scan_pair<true>(s, i, s.size() - 1, a, b);
  }

  // Once the marker proves common, filter by a second predicate in
  // parallel. The supplied interval fits both loads, including a
  // possible negative displacement to the preceding byte.
  size_t next_with(View s, size_t i, size_t end, const Bits& set,
                   int displacement) const {
    for (; end - i >= 32; i += 32) {
      auto p = s.data() + i;
#ifdef REXC_DETAIL_NEON
      auto match = [&](const char* q) {
        auto bytes = vld1q_u8(reinterpret_cast<const std::uint8_t*>(q));
        auto valid = vceqq_u8(bytes, vdupq_n_u8(a));
        if (b >= 0) valid |= vceqq_u8(bytes, vdupq_n_u8(b));
        return valid & ByteMask{set}.lanes(q + displacement);
      };
      auto lo = match(p), hi = match(p + 16);
      if (!vmaxvq_u8(lo | hi)) continue;
      auto mask = ByteMask::pack(lo, hi);
#else
      auto mask = ByteMask::equal(p, a);
      if (b >= 0) mask |= ByteMask::equal(p, b);
      mask &= ByteMask{set}.mask(p + displacement);
#endif
      if (mask) return i + std::countr_zero(mask);
    }
    for (; i < end; ++i)
      if ((s[i] == char(a) || (b >= 0 && s[i] == char(b))) &&
          set.has(static_cast<unsigned char>(*(s.data() + i + displacement))))
        return i;
    return View::npos;
  }

#ifdef REXC_DETAIL_AVX2
  // Resolve a two-byte set over 32..96 bytes. Overlap the last load so
  // the end of a short input never requires a scalar loop. An empty
  // optional means multiple positions and requires the regular iterator.
  std::optional<size_t> singleton(View s) const {
    auto mask = [&](size_t i) {
      auto v =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s.data() + i));
      auto x = _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(a)));
      auto y = _mm256_cmpeq_epi8(v, _mm256_set1_epi8(char(b)));
      return unsigned(_mm256_movemask_epi8(_mm256_or_si256(x, y)));
    };
    return unique_lane(s.size(), mask);
  }
#endif
};

// Three contiguous constraints. The caller bounds the final load by
// the last possible start. Only positive blocks need a lane reduction.
[[gnu::noinline]] inline size_t triple(View s, size_t i, size_t last, int a,
                                       int b, int c) {
#if defined(REXC_DETAIL_AVX2)
  auto mask = [&](const char* p) {
    auto eq = [](const char* q, int x) {
      return _mm256_cmpeq_epi8(
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(q)),
          _mm256_set1_epi8(char(x)));
    };
    return _mm256_and_si256(_mm256_and_si256(eq(p, a), eq(p + 1, b)),
                            eq(p + 2, c));
  };
  for (; i <= last && last - i >= 63; i += 64) {
    auto lo = mask(s.data() + i), hi = mask(s.data() + i + 32);
    if (_mm256_movemask_epi8(_mm256_or_si256(lo, hi))) {
      auto bits = unsigned(_mm256_movemask_epi8(lo)) |
                  (std::uint64_t(unsigned(_mm256_movemask_epi8(hi))) << 32);
      return i + std::countr_zero(bits);
    }
  }
#elif defined(REXC_DETAIL_NEON)
  auto mask = [&](const std::uint8_t* p) {
    auto eq = [](const std::uint8_t* q, int x) {
      return vceqq_u8(vld1q_u8(q), vdupq_n_u8(x));
    };
    return vandq_u8(vandq_u8(eq(p, a), eq(p + 1, b)), eq(p + 2, c));
  };
  for (; i <= last && last - i >= 63; i += 64) {
    auto p = reinterpret_cast<const std::uint8_t*>(s.data() + i);
    auto lo = vorrq_u8(mask(p), mask(p + 16));
    auto hi = vorrq_u8(mask(p + 32), mask(p + 48));
    if (vmaxvq_u8(vorrq_u8(lo, hi))) break;
  }
#endif
  // A short tail or positive NEON block can reuse the pair scanner.
  // The caller always verifies the complete literal.
  (void)b;
  return scan_pair<false>(s, i, last, a, c, 2);
}

// Find a byte in a contiguous starting class. Unsigned subtraction
// wraps bytes below the lower bound past the accepted span.
template <bool Outside = false>
inline size_t next_in(View s, size_t pos, Interval r) {
  unsigned span = r.hi - r.lo;
#ifdef REXC_DETAIL_AVX2
  if (s.size() - pos >= 32) {
    const auto low = _mm256_set1_epi8(char(r.lo));
    const auto width = _mm256_set1_epi8(char(span));
    auto lanes = [&](size_t at) {
      auto v =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s.data() + at));
      auto excess = _mm256_subs_epu8(_mm256_sub_epi8(v, low), width);
      unsigned mask = _mm256_movemask_epi8(
          _mm256_cmpeq_epi8(excess, _mm256_setzero_si256()));
      return Outside ? ~mask : mask;
    };
    const size_t last = s.size() - 32;
    for (; pos < last; pos += 32)
      if (auto mask = lanes(pos)) return pos + std::countr_zero(mask);
    if (auto mask = lanes(last)) return last + std::countr_zero(mask);
    return View::npos;
  }
#endif
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
  auto packet = [&](size_t at) {
#ifdef REXC_DETAIL_NEON
    auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + at));
    auto match = vcleq_u8(vsubq_u8(v, vdupq_n_u8(r.lo)), vdupq_n_u8(span));
    auto mask = vget_lane_u64(
        vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(match), 4)), 0);
    if constexpr (Outside) mask = ~mask;
#elif defined(REXC_DETAIL_SSSE3)
    auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + at));
    auto delta = _mm_sub_epi8(v, _mm_set1_epi8(char(r.lo)));
    auto excess = _mm_subs_epu8(delta, _mm_set1_epi8(char(span)));
    unsigned mask =
        _mm_movemask_epi8(_mm_cmpeq_epi8(excess, _mm_setzero_si128()));
    if constexpr (Outside) mask ^= 0xffffu;
#elif defined(REXC_DETAIL_WASM)
    auto v = wasm_v128_load(s.data() + at);
    auto delta = wasm_i8x16_sub(v, wasm_i8x16_splat(r.lo));
    unsigned mask =
        wasm_i8x16_bitmask(wasm_u8x16_le(delta, wasm_i8x16_splat(span)));
    if constexpr (Outside) mask ^= 0xffffu;
#endif
    return mask;
  };
  // Keep the main loop at a constant stride. Only a positive packet
  // needs lane extraction. Any overlapping lanes already missed.
#ifdef REXC_DETAIL_NEON
  constexpr int stride = 4;
#else
  constexpr int stride = 1;
#endif
  if (s.size() - pos >= 16) {
    const size_t last = s.size() - 16;
    for (; pos < last; pos += 16)
      if (auto mask = packet(pos)) return pos + std::countr_zero(mask) / stride;
    if (auto mask = packet(last)) return last + std::countr_zero(mask) / stride;
    return View::npos;
  }
#endif
  for (; pos < s.size(); ++pos)
    if ((unsigned(static_cast<unsigned char>(s[pos]) - r.lo) <= span) != Outside)
      return pos;
  return View::npos;
}

}  // namespace rexc::detail

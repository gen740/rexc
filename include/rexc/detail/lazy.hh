#pragma once
#include "scan.hh"

namespace rexc::detail {

// Ordered subsets for unanchored, capture-free searches. Each transition
// records which old start offset survives at each new instruction. This
// preserves greedy and leftmost-first semantics when several starts merge.
// The cache is private to one search, including for shared dynamic patterns.
struct LazySearch {
  using Byte = std::uint8_t;
  static constexpr int slots = 32, states = 48, edges = 256;

  struct State {
    Byte pc[slots];
    Byte count;
    bool locked;
  };

  struct Edge {
    Byte origin[slots];
    Byte dest;
  };

  State state[states];
  Edge edge[edges];
  std::uint16_t lookup[states][64];
  int used = 0, transitions = 0;

  // An accept blocks lower priority paths, including later starts. Keep
  // higher priority paths alive until they fail or replace the match.
  static bool close(const auto& p, State& dst, Edge& e, Bits& seen, int pc,
                    Byte origin) {
    if (seen.has(pc)) return true;
    seen.set(pc);
    auto n = p.code[pc];
    if (n.op == Op::alt) {
      if (!close(p, dst, e, seen, n.a, origin)) return false;
      return (dst.count && !dst.pc[dst.count - 1]) ||
             close(p, dst, e, seen, n.b, origin);
    }
    if ((n.op != Op::byte && n.op != Op::accept) || dst.count == slots)
      return false;
    dst.pc[dst.count] = Byte(pc);
    e.origin[dst.count++] = origin;
    if (!pc) dst.locked = true;
    return true;
  }

  int intern(const State& s, int width) {
    for (int i = 0; i < used; ++i) {
      const auto& t = state[i];
      if (t.count == s.count && t.locked == s.locked &&
          std::equal(s.pc, s.pc + s.count, t.pc))
        return i;
    }
    if (used == states) return -1;
    state[used] = s;
    std::fill_n(lookup[used], width, 0);
    return used++;
  }

  bool advance(const auto& p, int id, Byte c, Edge& e) {
    const auto& src = state[id];
    State dst{};
    dst.locked = src.locked;
    Bits seen;
    for (int i = 0; i < src.count && src.pc[i]; ++i) {
      auto n = p.code[src.pc[i]];
      if (!p.sets[n.a].has(c)) continue;
      if (!close(p, dst, e, seen, n.b, Byte(i))) return false;
      if (dst.count && !dst.pc[dst.count - 1]) break;
    }
    if (!dst.locked && !close(p, dst, e, seen, p.entry, slots)) return false;
    int next = intern(dst, p.width);
    if (next < 0) return false;
    e.dest = Byte(next);
    return true;
  }

  // Find a byte in a contiguous starting class. Unsigned subtraction
  // wraps bytes below the lower bound past the accepted span.
  static size_t next_in(View s, size_t pos, Interval r) {
    unsigned span = r.hi - r.lo;
    for (; s.size() - pos >= 16; pos += 16) {
#ifdef REXC_NEON_SCAN
      auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + pos));
      auto match = vcleq_u8(vsubq_u8(v, vdupq_n_u8(r.lo)), vdupq_n_u8(span));
      auto mask = vget_lane_u64(
          vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(match), 4)), 0);
      if (mask) return pos + std::countr_zero(mask) / 4;
#elif defined(REXC_SSSE3_SCAN)
      auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + pos));
      auto delta = _mm_sub_epi8(v, _mm_set1_epi8(char(r.lo)));
      auto excess = _mm_subs_epu8(delta, _mm_set1_epi8(char(span)));
      unsigned mask =
          _mm_movemask_epi8(_mm_cmpeq_epi8(excess, _mm_setzero_si128()));
      if (mask) return pos + std::countr_zero(mask);
#elif defined(REXC_WASM_SCAN)
      auto v = wasm_v128_load(s.data() + pos);
      auto delta = wasm_i8x16_sub(v, wasm_i8x16_splat(r.lo));
      unsigned mask =
          wasm_i8x16_bitmask(wasm_u8x16_le(delta, wasm_i8x16_splat(span)));
      if (mask) return pos + std::countr_zero(mask);
#else
      break;
#endif
    }
    for (; pos < s.size(); ++pos)
      if (unsigned(static_cast<unsigned char>(s[pos]) - r.lo) <= span)
        return pos;
    return View::npos;
  }

  // False requests a fresh Thompson search from the original offset.
  // Never publish a partial result on a cache or unsupported-op miss.
  [[gnu::noinline]] static bool search(const auto& p, View s, size_t start,
                                       auto* out) {
    LazySearch cache;
    State initial{};
    Edge seed;
    Bits seen;
    if (p.width > 64 || p.names.size() != 1 || start > s.size() ||
        !close(p, initial, seed, seen, p.entry, slots))
      return false;
    Bits initials;
    if (!initial.locked) {
      for (int j = 0; j < initial.count; ++j) {
        auto& set = p.sets[p.code[initial.pc[j]].a];
        for (int k = 0; k < 4; ++k) initials.words[k] |= set.words[k];
      }
    }
    Starts starts(initials);
    Interval range(initials);
    bool skip = starts.a >= 0 || (range.hi >= 0 && range.hi - range.lo < 32);
    int id = cache.intern(initial, p.width);
    size_t offsets[2][slots + 1];
    std::fill_n(offsets[0], initial.count, start);
    size_t bank = 0, begin = View::npos, end = 0;
    for (size_t pos = start;; ++pos) {
      const auto& current = cache.state[id];
      if (current.count && !current.pc[current.count - 1]) {
        begin = offsets[bank][current.count - 1];
        end = pos;
        if (current.count == 1) break;
      }
      if (pos == s.size() || !current.count) break;
      // Every active instruction is a member of the initial closure.
      // Only a skipped byte proves that all earlier starts are dead.
      if (!id && skip) {
        auto next = starts.a >= 0 ? starts.next(s, pos) : next_in(s, pos, range);
        if (next == View::npos) break;
        if (next != pos) {
          pos = next;
          std::fill_n(offsets[bank], initial.count, pos);
        }
      }
      auto c = static_cast<Byte>(s[pos]);
      auto& ix = cache.lookup[id][p.classes[c]];
      if (!ix) {
        if (cache.transitions == edges ||
            !cache.advance(p, id, c, cache.edge[cache.transitions]))
          return false;
        ix = static_cast<std::uint16_t>(++cache.transitions);
      }
      const auto& e = cache.edge[ix - 1];
      id = e.dest;
      offsets[bank][slots] = pos + 1;
      for (int j = 0; j < cache.state[id].count; ++j)
        offsets[1 - bank][j] = offsets[bank][e.origin[j]];
      bank = 1 - bank;
    }
    if (begin != View::npos) out[0] = s.substr(begin, end - begin);
    return true;
  }
};

}  // namespace rexc::detail

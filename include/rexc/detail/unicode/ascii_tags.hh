#pragma once
#include <array>
#include <bit>
#include <limits>
#include <mutex>

#include "../scan/fixed_mask.hh"
#include "../scan/ordered_scan.hh"

namespace rexc::detail {

// Precompute ordered epsilon closures for short ASCII subjects. Each edge
// consumes one byte or accepts, with all intervening saves at one offset.
class AsciiTags {
  static constexpr std::uint16_t miss = 65535, accept = miss - 1;

  struct Edge {
    std::uint16_t next = miss, other = 0;
    std::uint32_t saves = 0;
  };

  std::vector<Edge> table;
  std::once_flag ready;
  static constexpr unsigned stride = 129;
  static_assert(limit * stride < accept);

  void build(const Program& p, const OrderedScan& plan) {
    std::vector<Edge> rows(p.code.size() * stride);
    for (int pc = 1; pc < int(p.code.size()); ++pc) {
      auto n = p.code[pc];
      if (n.op != Op::byte && n.op != Op::save && n.op != Op::alt &&
          n.op != Op::lazy)
        return;
    }
    bool heads[limit]{};
    heads[p.entry] = true;
    for (auto n : p.code)
      if (n.op == Op::byte) heads[n.b] = true;
    for (int pc = 0; pc < int(p.code.size()); ++pc) {
      if (!heads[pc]) continue;
      for (int c = 0; c <= 128; ++c) {
        unsigned tail = pc * stride + c;
        Bits seen;
        auto visit = [&](auto&& self, int i, unsigned saves) -> bool {
          if (seen.has(i)) return true;
          seen.set(i);
          auto n = p.code[i];
          if (n.op == Op::save) return self(self, n.b, saves | (1u << n.a));
          if (n.op == Op::alt || n.op == Op::lazy) {
            if (n.op == Op::lazy) std::swap(n.a, n.b);
            return self(self, n.a, saves) && self(self, n.b, saves);
          }
          if (i && (c == 128 || !plan.first[i].bytes.has(c))) return true;
          if (rows[tail].next != miss) {
            if (rows.size() >= 65536) return false;
            rows[tail].other = std::uint16_t(rows.size());
            tail = rows.size();
            rows.emplace_back();
          }
          rows[tail].saves = saves;
          rows[tail].next = std::uint16_t(i ? n.b * stride : accept);
          return true;
        };
        if (!visit(visit, pc, 0)) return;
      }
    }
    table.swap(rows);
  }

 public:
  // One mask bit per boundary. 255 is reserved for absent captures.
  static constexpr size_t slots = std::numeric_limits<std::uint32_t>::digits / 2;
  static constexpr unsigned char absent = 255;
  using Offsets = std::array<unsigned char, 2 * slots>;

  static bool eligible(View s) {
    if (s.size() >= absent) return false;
    if (s.size() < 32)
      return std::all_of(s.begin(), s.end(),
                         [](unsigned char c) { return c < 128; });
    for (size_t i = 0; i + 32 < s.size(); i += 32)
      if (!FixedMask::ascii_block(s.data() + i)) return false;
    return FixedMask::ascii_block(s.data() + s.size() - 32);
  }

  bool prepare(const Program& p, const OrderedScan& plan) {
    std::call_once(ready, [&] { build(p, plan); });
    return !table.empty();
  }

  bool search(const Program& p, View s, size_t start, Capture& hit,
              Offsets& regs) const {
    struct Frame {
      unsigned edge, pos, used;
    };

    struct Save {
      unsigned mask, pos;
    };

    Frame stack[64];
    Save trail[256];
    unsigned budget = 128 + 32 * unsigned(s.size());
    for (; start + p.min_bytes <= s.size(); ++start) {
      unsigned i = unsigned(start), top = 0, used = 0;
      auto byte = [&](unsigned at) {
        return at < s.size() ? unsigned((unsigned char)s[at]) : 128u;
      };
      auto ix = p.entry * stride + byte(i);
      for (;;) {
        if (!budget--) return false;
        auto e = table[ix];
        if (e.next < accept) {
          auto next = e.next + byte(i + 1);
          if (e.other) {
            if (top == std::size(stack)) return false;
            stack[top++] = {e.other, i, used};
          }
          if (e.saves) trail[used++] = {e.saves, i};
          ++i;
          ix = next;
          continue;
        }
        if (e.next == miss) {
          if (!top) break;
          auto f = stack[--top];
          ix = f.edge;
          i = f.pos;
          used = f.used;
          continue;
        }
        if (e.saves) trail[used++] = {e.saves, i};
#if defined(REXC_DETAIL_AVX2)
        // Expand the four save bytes into a lane per capture boundary.
        auto which = _mm256_setr_epi64x(
            0, 0x0101010101010101LL, 0x0202020202020202LL, 0x0303030303030303LL);
        auto bits = _mm256_set1_epi64x(0x8040201008040201ULL);
        auto values = _mm256_set1_epi8(char(absent));
        for (unsigned j = 0; j < used; ++j) {
          auto mask =
              _mm256_shuffle_epi8(_mm256_set1_epi32(trail[j].mask), which);
          auto preserve = _mm256_cmpeq_epi8(_mm256_and_si256(mask, bits),
                                            _mm256_setzero_si256());
          values = _mm256_blendv_epi8(_mm256_set1_epi8(char(trail[j].pos)),
                                      values, preserve);
        }
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(regs.data()), values);
#elif defined(REXC_DETAIL_NEON)
        {
          // Replay each save mask once. A lane holds one capture boundary,
          // and later writes take priority over earlier ones in a repeat.
          constexpr uint8x16_t bits = {1, 2, 4, 8, 16, 32, 64, 128,
                                       1, 2, 4, 8, 16, 32, 64, 128};
          constexpr uint8x16_t first = {0, 0, 0, 0, 0, 0, 0, 0,
                                        1, 1, 1, 1, 1, 1, 1, 1};
          constexpr uint8x16_t last = {2, 2, 2, 2, 2, 2, 2, 2,
                                       3, 3, 3, 3, 3, 3, 3, 3};
          auto lo = vdupq_n_u8(absent), hi = lo;
          for (unsigned j = 0; j < used; ++j) {
            auto mask = vreinterpretq_u8_u32(vdupq_n_u32(trail[j].mask));
            auto pos = vdupq_n_u8(static_cast<unsigned char>(trail[j].pos));
            lo = vbslq_u8(vtstq_u8(vqtbl1q_u8(mask, first), bits), pos, lo);
            hi = vbslq_u8(vtstq_u8(vqtbl1q_u8(mask, last), bits), pos, hi);
          }
          vst1q_u8(regs.data(), lo);
          vst1q_u8(regs.data() + 16, hi);
        }
#else
        {
          regs.fill(absent);
          for (unsigned j = 0; j < used; ++j)
            for (auto bits = trail[j].mask; bits; bits &= bits - 1)
              regs[std::countr_zero(bits)] =
                  static_cast<unsigned char>(trail[j].pos);
        }
#endif
        hit = s.substr(start, i - start);
        return true;
      }
    }
    hit.reset();
    return true;
  }
};

}  // namespace rexc::detail

#pragma once
#include <mutex>

#include "../scan/fixed_mask.hh"
#include "../scan/ordered_scan.hh"

namespace rexc::detail {

// Precompute ordered epsilon closures for short ASCII subjects. Each edge
// consumes one byte or accepts, with all intervening saves at one offset.
class AsciiTags {
  struct Edge {
    std::uint32_t saves = 0;
    std::uint16_t next = 0, other = 0;
  };

  std::vector<Edge> table;
  std::once_flag ready;
  static constexpr unsigned stride = 129;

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
          if (rows[tail].next) {
            if (rows.size() >= 65536) return false;
            rows[tail].other = std::uint16_t(rows.size());
            tail = rows.size();
            rows.emplace_back();
          }
          rows[tail].saves = saves;
          rows[tail].next = std::uint16_t(i ? n.b * stride + 1 : 65535);
          return true;
        };
        if (!visit(visit, pc, 0)) return;
      }
    }
    table.swap(rows);
  }

 public:
  static bool eligible(View s) {
    if (s.size() >= 255) return false;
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
              unsigned char* regs) const {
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
      auto byte = [&] {
        return i < s.size() ? unsigned((unsigned char)s[i]) : 128u;
      };
      auto ix = p.entry * stride + byte();
      for (;;) {
        if (!budget--) return false;
        auto e = table[ix];
        if (!e.next) {
          if (!top) break;
          auto f = stack[--top];
          ix = f.edge;
          i = f.pos;
          used = f.used;
          continue;
        }
        if (e.other) {
          if (top == std::size(stack)) return false;
          stack[top++] = {e.other, i, used};
        }
        if (e.saves) trail[used++] = {e.saves, i};
        if (e.next == 65535) {
          std::fill_n(regs, 32, 255);
          for (unsigned j = 0; j < used; ++j)
            for (auto bits = trail[j].mask; bits; bits &= bits - 1)
              regs[std::countr_zero(bits)] =
                  static_cast<unsigned char>(trail[j].pos);
          hit = s.substr(start, i - start);
          return true;
        }
        ++i;
        ix = e.next - 1 + byte();
      }
    }
    hit.reset();
    return true;
  }
};

}  // namespace rexc::detail

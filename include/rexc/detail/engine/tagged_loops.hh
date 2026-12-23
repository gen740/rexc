#pragma once
#include "../base/util.hh"
#include "../scan/scan_class.hh"

namespace rexc::detail {

// Optional accelerators for wildcard loops in a compact ordered graph.
// Character columns cover Unicode and raw bytes. Non-ASCII input always
// stops a forward block and is always a possible reverse candidate.
struct TaggedLoops {
  using Mask = uint64_t;
  Mask greedy = 0, lazy = 0;
  ClassRun quiet;
  unsigned char reserve = 0;
  Bits tail, prior;
  bool bounded = false, pair = false, required = false;

  // Compute a closure through assertions and saves. PC 0 is accept.
  static constexpr Mask closure(const auto& p, Mask pcs, bool reverse) {
    Mask before;
    do {
      before = pcs;
      for (size_t i = 1; i < p.code.size(); ++i) {
        auto n = p.code[i];
        if (n.op == Op::byte) continue;
        Mask next = Mask{1} << n.b;
        if (n.op == Op::alt || n.op == Op::lazy) next |= Mask{1} << n.a;
        Mask here = Mask{1} << i;
        if (reverse ? (next & pcs) : (here & pcs)) pcs |= reverse ? here : next;
      }
    } while (pcs != before);
    return pcs;
  }

  constexpr void build(const auto& p, Mask wide, auto predicates) {
    if (!wide || p.code.size() > 64) return;
    Mask exits = 0;
    bool absolute_end = false;
    for (size_t pc = 1; pc < p.code.size(); ++pc) {
      auto n = p.code[pc];
      absolute_end |= n.op == Op::end;
      if ((n.op != Op::alt && n.op != Op::lazy) || !(wide & (Mask{1} << n.a)) ||
          p.code[n.a].b != int(pc))
        continue;
      if (n.op == Op::alt) {
        greedy |= Mask{1} << pc;
      } else {
        auto next = closure(p, Mask{1} << n.b, false);
        if (next & 1) continue;
        lazy |= Mask{1} << pc;
        exits |= next;
      }
    }
    // Leave enough bytes to verify a short acyclic exit. Back edges
    // retain a speculative window and a failed trial always retries.
    if (greedy) {
      unsigned char width[64]{};
      for (size_t pc = 1; pc < p.code.size(); ++pc) {
        auto n = p.code[pc];
        auto tail = [&](int to) {
          return size_t(to) < pc ? int(width[to]) : 16;
        };
        if (greedy & (Mask{1} << pc))
          reserve = base::max<int>(reserve, tail(n.b));
        int remaining = tail(n.b) + (n.op == Op::byte);
        if (n.op == Op::alt || n.op == Op::lazy)
          remaining = base::max(remaining, tail(n.a));
        width[pc] = base::min(16, remaining);
      }
    }
    if (lazy)
      for (unsigned c = 0; c < 128; ++c)
        if (c != '\n' && !(predicates(c) & exits))
          quiet.masks[c & 15] |= 1u << (c >> 4);

    // Truncating after the last possible match must not make an end
    // assertion true. Both byte tests are necessary, never sufficient.
    if (!(lazy | greedy)) return;
    auto previous = [&](Mask pcs, Bits& bytes) {
      Mask next = closure(p, pcs, true);
      if (next & (Mask{1} << p.entry)) return Mask{0};
      Mask result = 0;
      for (size_t i = 1; i < p.code.size(); ++i) {
        auto n = p.code[i];
        if (n.op == Op::byte && (next & (Mask{1} << n.b)))
          result |= Mask{1} << i;
      }
      bytes.range(128, 255);
      for (unsigned c = 0; c < 128; ++c)
        if (result & predicates(c)) bytes.set(c);
      return result;
    };
    auto last = previous(1, tail);
    if (!last) return;
    required = true;
    bounded = !absolute_end;
    pair = previous(last, prior) && (prior.words[0] & prior.words[1]) != ~Mask{};
  }

  // A greedy trial can discard lower-priority threads after proving
  // every skipped byte belongs to the loop. Cover the final partial
  // vector by overlapping the last successful block.
  size_t greedy_end(View s, size_t at) const {
    static constexpr auto bytes = [] {
      ClassRun result;
      base::fill_n(result.masks, 16, 255);
      result.masks[10] &= ~1u;
      return result;
    }();
    if (s.size() - at < 32) return at;
    auto limit = s.size() - reserve;
    auto end = bytes.skip_blocks(s.substr(0, limit), at);
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_WASM) || \
    defined(REXC_DETAIL_SSSE3)
    if (end < limit && limit - end < 16 &&
        bytes.vector_test(s.substr(limit - 16, 16)))
      end = limit;
#else
    while (end < limit && static_cast<unsigned char>(s[end]) < 128 &&
           s[end] != '\n')
      ++end;
#endif
    return end;
  }

  bool possible_end(View s) const {
    return !required ||
           (!s.empty() && tail.has(static_cast<unsigned char>(s.back())) &&
            (!pair || (s.size() >= 2 &&
                       prior.has(static_cast<unsigned char>(s[s.size() - 2])))));
  }

  size_t limit(View s) const {
    size_t n = s.size();
    if (n <= size_t(pair)) return n;
    if (tail.has(static_cast<unsigned char>(s[n - 1])) &&
        (!pair || prior.has(static_cast<unsigned char>(s[n - 2]))))
      return n;
    while (n >= 32 + size_t(pair)) {
      auto data = s.data() + n - 32;
      auto bits = ByteMask{tail}.mask(data);
      if (pair && bits) bits &= ByteMask{prior}.mask(data - 1);
      if (bits) return n - base::countl_zero(bits);
      n -= 32;
    }
    while (n > size_t(pair)) {
      if (tail.has(static_cast<unsigned char>(s[n - 1])) &&
          (!pair || prior.has(static_cast<unsigned char>(s[n - 2]))))
        return n;
      --n;
    }
    return 0;
  }
};

}  // namespace rexc::detail

#pragma once
#include "../base/util.hh"
#include "../engine/run.hh"
#include "scan_keys.hh"
#include "triple_keys.hh"

namespace rexc::detail {

// An alternative has a fixed head and either a terminal class loop or
// a bounded run of optional copies before a fixed tail. Only the bounded
// run can require retrying a tail. Its size is capped at compilation.
struct KeyChoices {
  struct Branch {
    int head = 0, body = -1, tail = 0;
    bool keyed = false;
    uint32_t key = 0;
    int tail_byte = -1;
    size_t prefix = 0, optional = 0, suffix = 0;
  };

  static constexpr size_t capacity = 8;
  Branch branches[capacity]{};
  PairKeyTable<capacity> keys;
  size_t count = 0;
  TripleKeys triple;
  DistantKeys distant;
#ifdef REXC_DETAIL_NEON
  // Four low nibbles survive ASCII folding. Intersect branch bits at
  // a common alignment, then let verify resolve any nibble collisions.
  uint8_t nibbles[4][16]{};
  bool fingerprint = false;

  size_t skip_prefixes(View s, size_t pos) const {
    while (s.size() - pos >= 19) {
      auto p = reinterpret_cast<const uint8_t*>(s.data() + pos);
      auto lookup = [&](int i) {
        return vqtbl1q_u8(vld1q_u8(nibbles[i]),
                          vandq_u8(vld1q_u8(p + i), vdupq_n_u8(15)));
      };
      auto hits = vandq_u8(vandq_u8(lookup(0), lookup(1)),
                           vandq_u8(lookup(2), lookup(3)));
      if (vmaxvq_u8(hits)) {
        auto mask = vtstq_u8(hits, hits);
        auto packed = vshrn_n_u16(vreinterpretq_u16_u8(mask), 4);
        return pos +
               base::countr_zero(vget_lane_u64(vreinterpret_u64_u8(packed), 0)) /
                   4;
      }
      pos += 16;
    }
    return keys.next(s, pos);
  }
#endif

  bool collect(const Program& p, int pc, size_t depth = 0) {
    if (depth == base::size(branches)) return false;
    if (count == base::size(branches)) return false;
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, n.a, depth + 1) &&
             collect(p, n.b, depth + 1);
    auto& branch = branches[count++];
    branch.head = pc;
    while (p.code[pc].op == Op::byte) {
      ++branch.prefix;
      pc = p.code[pc].b;
    }
    if (branch.prefix < 2) return false;
    int x = folded_key(p.sets[n.a]), y = folded_key(p.sets[p.code[n.b].a]);
    if (x < 0 || y < 0 || !keys.add(x, y)) return false;
    // Normalize chained optional splits and a run whose skips all
    // jump to one exit. A shared exit must be reached on every skip.
    int exit = -1;
    while (p.code[pc].op == Op::alt) {
      auto split = p.code[pc], child = p.code[split.a];
      if (child.op != Op::byte || (branch.body >= 0 && child.a != branch.body))
        return false;
      branch.body = child.a;
      if (child.b == pc && !split.b && !branch.optional) return true;
      if (child.b >= pc || split.b >= pc) return false;
      if (child.b != split.b && exit < 0) exit = split.b;
      if (exit >= 0 && split.b != exit) return false;
      ++branch.optional;
      pc = child.b;
      if (pc == exit) exit = -1;
    }
    if (exit >= 0) return false;
    branch.tail = pc;
    if (pc && p.code[pc].op == Op::byte) {
      Interval r(p.sets[p.code[pc].a]);
      if (r.lo == r.hi) branch.tail_byte = r.lo;
    }
    while (p.code[pc].op == Op::byte) {
      ++branch.suffix;
      pc = p.code[pc].b;
    }
    return !pc;
  }

  // Bound verifier work per candidate, including overlapping suffixes.
  // This budget counts byte comparisons, independent of lowering layout.
  bool within_budget() const {
    size_t budget = limit * 8;
    for (size_t i = 0; i < count; ++i) {
      const auto& b = branches[i];

      auto work = b.prefix + b.optional + (b.optional + 1) * b.suffix;
      if (work > budget) return false;
      budget -= work;
    }
    return true;
  }

  bool standalone() const {
    return base::all_of(branches, branches + count,
                        [](const auto& b) { return b.optional && b.suffix; });
  }

  void refine(const Program& p) {
    if (count >= 2) {
      for (size_t i = 0; i < count; ++i) {
        auto& b = branches[i];
        if (b.prefix < 4) continue;
        unsigned char key[4];
        int pc = b.head;
        b.keyed = true;
        for (auto& byte : key) {
          int x = folded_key(p.sets[p.code[pc].a]);
          if (x < 0) b.keyed = false;
          byte = static_cast<unsigned char>(x);
          pc = p.code[pc].b;
        }
        __builtin_memcpy(&b.key, key, 4);
      }
    }
    refine_pairs(p);
#ifdef REXC_DETAIL_AVX2
    if (keys.fold && count >= 3) refine_folded(p);
#endif
#ifdef REXC_DETAIL_NEON
    if (count >= 3 && keys.fold) {
      for (size_t i = 0; i < count; ++i) {
        if (!branches[i].keyed) return;
        auto key = reinterpret_cast<const unsigned char*>(&branches[i].key);
        for (int j = 0; j < 4; ++j) nibbles[j][key[j] & 15] |= 1u << i;
      }
      fingerprint = true;
    }
#endif
    if (count != 2) return;
    if (!keys.fold) {
      auto a = branches[0].head, b = branches[1].head;
      const auto length = base::min(branches[0].prefix, branches[1].prefix);
      for (size_t i = 0; i < length; ++i) {
        Interval x(p.sets[p.code[a].a]), y(p.sets[p.code[b].a]);
        if (x.lo == x.hi && y.lo == y.hi) distant.observe(i, x.lo, y.lo);
        a = p.code[a].b;
        b = p.code[b].b;
      }
      if (distant.gap) return;
    }
#ifdef REXC_DETAIL_AVX2
    if (!keys.fold && branches[0].optional && branches[1].optional &&
        branches[0].prefix >= 4 && branches[1].prefix >= 4) {
      auto first = p.code[branches[0].head], second = p.code[branches[1].head];
      if (Interval(p.sets[first.a]).lo <= 'Z' &&
          Interval(p.sets[second.a]).lo <= 'Z')
        return;
    }
#endif
    triple.ready = triple.add(p, branches[0].head, 0, 0, keys.fold) &&
                   triple.add(p, branches[1].head, 1, 0, keys.fold);
  }

#ifdef REXC_DETAIL_AVX2
  // A third byte can reject common two-letter prefixes. Use the same
  // displacement for every arm and keep verifying each candidate.
  void refine_folded(const Program& p) {
    decltype(keys) spaced;
    int gain = 0;
    for (size_t i = 0; i < count; ++i) {
      if (branches[i].prefix < 3) return;
      auto first = p.code[branches[i].head];
      auto second = p.code[first.b];
      auto third = p.code[second.b];
      int a = folded_key(p.sets[first.a]);
      int b = folded_key(p.sets[second.a]);
      int c = folded_key(p.sets[third.a]);
      if (c < 0 || !spaced.add(a, c)) return;
      gain += letter_rank(b) - letter_rank(c);
    }
    if (gain > 0 && spaced.count >= keys.count) {
      spaced.lut.gap = 2;
      keys = spaced;
    }
  }
#endif

  // Keep the folded filter unless every branch admits an exact pair.
  void refine_pairs(const Program& p) {
    decltype(keys) exact;
    exact.fold = false;
    for (size_t i = 0; i < count; ++i) {
      auto n = p.code[branches[i].head];
      Interval a(p.sets[n.a]), b(p.sets[p.code[n.b].a]);
      if (a.lo < 0 || b.lo < 0 || a.lo != a.hi || b.lo != b.hi) return;
      if (!exact.add(a.lo, b.lo)) return;
    }
    keys = exact;
  }

  static bool check(const Program& p, View s, size_t at, int pc) {
    while (p.code[pc].op == Op::byte) {
      auto n = p.code[pc];
      if (!p.sets[n.a].has((unsigned char)s[at++])) return false;
      pc = n.b;
    }
    return true;
  }

  static Capture verify(const Program& p, View s, size_t pos, const Branch& b) {
    if (s.size() - pos < b.prefix + b.suffix) return {};
    // A bounded gap permits checking the entire possible tail window
    // before walking either the head or the gap.
    if (b.tail_byte >= 0) {
      auto available = s.size() - pos - b.prefix - b.suffix;
      if (!__builtin_memchr(s.data() + pos + b.prefix, b.tail_byte,
                            base::min(available, b.optional) + 1))
        return {};
    }
    if (!check(p, s, pos, b.head)) return {};
    size_t first = pos + b.prefix, end = first;
    if (b.body >= 0) {
      auto& set = p.sets[b.body];
      auto stop = s.size() - b.suffix;
      if (b.optional) stop = first + base::min(stop - first, b.optional);
      while (end < stop && set.has((unsigned char)s[end])) ++end;
    }
    for (;;) {
      if (!b.tail || check(p, s, end, b.tail))
        return s.substr(pos, end - pos + b.suffix);
      if (end == first) break;
      --end;
    }
    return {};
  }

  Capture anchored(const Program& p, View s, bool full) const {
    for (size_t i = 0; i < count; ++i) {
      auto hit = verify(p, s, 0, branches[i]);
      // verify tries tail offsets from longest to shortest, so a
      // shorter hit rules out a full match for this branch only.
      if (hit && (!full || hit->size() == s.size())) return hit;
    }
    return {};
  }

  Capture search(const Program& p, View s, size_t pos) const {
    for (; pos < s.size(); ++pos) {
      if (distant.gap)
        pos = distant.next(s, pos);
      else if (triple.ready)
        pos = keys.fold ? triple.next<true>(s, pos) : triple.next(s, pos);
#ifdef REXC_DETAIL_AVX2
      else if (keys.lut.gap == 2)
        pos = keys.next<2>(s, pos);
#elif defined(REXC_DETAIL_NEON)
      else if (fingerprint)
        pos = skip_prefixes(s, pos);
#endif
      else
        pos = keys.next(s, pos);
      if (pos == View::npos) break;
      if (count >= 2 && s.size() - pos >= 4) {
        uint32_t sample;
        __builtin_memcpy(&sample, s.data() + pos, 4);
        sample |= 0x20202020u;
        for (size_t i = 0; i < count; ++i) {
          const auto& b = branches[i];
          if (b.keyed && sample != b.key) continue;
          if (auto hit = verify(p, s, pos, b)) return hit;
        }
        continue;
      }
      for (size_t i = 0; i < count; ++i) {
        if (auto hit = verify(p, s, pos, branches[i])) return hit;
      }
    }
    return {};
  }
};

}  // namespace rexc::detail

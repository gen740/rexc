#pragma once
#include "../engine/run.hh"
#include "scan_class.hh"
#include "triple_keys.hh"

namespace rexc::detail {

// Each branch has a fixed-width prefix, possibly with captures and line
// anchors. A terminal greedy class loop is safe only when no later check
// can fail. Verify candidates in source order, including ties at one start.
struct BranchFilter {
  struct Branch {
    int pc;
    Filter filter;
    size_t width;
  };

  Branch branches[4]{};
  size_t count = 0;
  Interval initial{Bits{}};
  int common = -1;
  Bits second;
  TripleKeys triples;
  // Equal-width literal alternatives converging on one repeated class.
  int shared_tail = -1;
  unsigned run_length = 0;
  unsigned prefix_width = 0;
  std::uint64_t literals[4]{};
  ClassRun suffix;

  // A common first byte allows grep to reject the whole line before
  // setting up per-branch cursors or capture storage.
  size_t candidate(const auto& p, View text) const {
    if (common < 0) return 0;
    if (text.size() < p.min_bytes) return View::npos;
    auto prefix = text.substr(0, text.size() - p.min_bytes + 1);
    size_t i = 0;
    while ((i = prefix.find(char(common), i)) != View::npos) {
      if (second.has(static_cast<unsigned char>(text[i + 1]))) return i;
      ++i;
    }
    return i;
  }

  constexpr bool build(const auto& p, int entry) {
    if (p.code.size() > limit || p.names.size() > inline_slots ||
        p.code[entry].op != Op::alt || !collect(p, entry))
      return false;
    prepare(p);
    return true;
  }

  void prepare_run(const Program& p) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
    if (std::endian::native != std::endian::little || shared_tail < 0 ||
        !prefix_width || prefix_width > sizeof(literals[0]) ||
        prefix_width + 16 > p.min_bytes)
      return;
    const auto& set = p.sets[p.code[shared_tail].a];
    if (set.words[2] || set.words[3]) return;
    for (int word = 0; word < 2; ++word) {
      for (auto bits = set.words[word]; bits; bits &= bits - 1) {
        auto i = word * 64 + std::countr_zero(bits);
        suffix.masks[i & 15] |= 1 << (i >> 4);
      }
    }
    run_length = p.min_bytes - prefix_width;
#else
    (void)p;
#endif
  }

 private:
  constexpr void common_head(const auto& p) {
    if (p.min_bytes < 2) return;
    int value = -1;
    for (size_t i = 0; i < count; ++i) {
      auto head = p.code[branches[i].pc];
      if (head.op != Op::byte || p.code[head.b].op != Op::byte) return;
      auto r = Interval(p.sets[head.a]);
      if (r.lo != r.hi || (i && r.lo != value)) return;
      value = r.lo;
      for (int j = 0; j < 4; ++j)
        second.words[j] |= p.sets[p.code[head.b].a].words[j];
    }
    common = value;
  }

  constexpr void prepare(const auto& p) {
    common_head(p);
    triples.ready = count == 2 && branches[0].filter.offset == 1 &&
                    branches[1].filter.offset == 1 &&
                    triples.add(p, branches[0].pc, 0, 1) &&
                    triples.add(p, branches[1].pc, 1, 1);
    Bits bytes;
    for (size_t i = 0; i < count; ++i) {
      auto pc = branches[i].pc;
      while (p.code[pc].op == Op::save) pc = p.code[pc].b;
      auto head = p.code[pc];
      if (head.op != Op::byte || !branches[i].filter.offset) return;
      for (int j = 0; j < 4; ++j) bytes.words[j] |= p.sets[head.a].words[j];
    }
    auto r = Interval(bytes);
    if (r.hi >= 0 && r.hi - r.lo < 32) initial = r;
  }

  constexpr bool collect(const auto& p, int pc) {
    if (count == std::size(branches)) return false;
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, n.a) && collect(p, n.b);
    auto& b = branches[count++];
    b.pc = pc;
    bool loop = false;
    // Only a literal prefix followed by a shared homogeneous class
    // run qualifies for the exact-width SIMD verifier. Keep collecting
    // ordinary branch probes when that stronger proof fails.
    bool candidate = p.min_bytes > 16 && (count == 1 || shared_tail >= 0);
    for (; pc; pc = n.b) {
      if (candidate && count > 1 && pc == shared_tail &&
          b.width == prefix_width) {
        b.width = branches[0].width;
        return b.filter.gap != 0;
      }
      n = p.code[pc];
      if (n.op == Op::save) continue;
      if (loop) return false;
      if (n.op != Op::byte) candidate = false;
      if (n.op == Op::begin || n.op == Op::end) continue;
      if (n.op == Op::alt) {
        auto child = p.code[n.a];
        if (child.op != Op::byte || child.b != pc) return false;
        loop = true;
        continue;
      }
      if (n.op != Op::byte) return false;
      if (candidate && count == 1 && shared_tail >= 0) {
        if (p.code[shared_tail].a == n.a) {
          ++b.width;
          continue;
        }
        candidate = false;
      }
      Interval r(p.sets[n.a]);
      if (r.lo == r.hi) {
        b.filter.add(r.lo, b.width);
        if (candidate && b.width < sizeof(literals[0]))
          literals[count - 1] |= std::uint64_t(r.lo) << (8 * b.width);
        else
          candidate = false;
      } else if (candidate && count == 1) {
        shared_tail = pc;
        prefix_width = b.width;
      } else {
        candidate = false;
      }
      ++b.width;
    }
    if (!candidate || count > 1) shared_tail = -1;
    return b.filter.gap != 0;
  }

  template <bool Tagged>
  static bool verify(const auto& p, View s, size_t start, int pc, Capture* out) {
    size_t pos = start, offsets[inline_tags]{};
    while (pc) {
      auto n = p.code[pc];
      if (n.op == Op::byte) {
        if (!p.sets[n.a].has((unsigned char)s[pos])) return false;
        ++pos;
      } else if (n.op == Op::alt) {
        auto& set = p.sets[p.code[n.a].a];
        while (pos < s.size() && set.has((unsigned char)s[pos])) ++pos;
      } else if (n.op == Op::begin) {
        if (pos && (!n.a || s[pos - 1] != '\n')) return false;
      } else if (n.op == Op::end) {
        if (pos < s.size() && (!n.a || s[pos] != '\n')) return false;
      } else if constexpr (Tagged) {
        offsets[n.a] = pos - start + 1;
      }
      pc = n.b;
    }
    out[0] = s.substr(start, pos - start);
    if constexpr (!Tagged) return true;
    for (size_t j = 1; j < p.names.size(); ++j) {
      auto end = offsets[2 * j + 1];
      // Outer opening tags can precede the top-level split.
      auto begin = offsets[2 * j] ? offsets[2 * j] : 1;
      if (end) out[j] = s.substr(start + begin - 1, end - begin);
    }
    return true;
  }

 public:
  bool fits(View text) const {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
    std::uint64_t word = 0;
    std::memcpy(&word, text.data(), prefix_width);
    for (size_t i = 0; i < count; ++i)
      if (word == literals[i])
        return suffix.vector_test(text.substr(prefix_width));
#else
    (void)text;
#endif
    return false;
  }

  template <bool Tagged = true>
  void search(const auto& p, View s, size_t start, Capture* out) const {
    if (triples.ready) {
      // A selective leading range can reject a whole region before
      // inspecting a frequent interior triple.
      if (initial.hi >= 0) {
        start = next_in(s, start, initial);
        if (start == View::npos) return;
      }
      while (start < s.size()) {
        size_t hit = triples.next(s, start + 1);
        if (hit == View::npos) return;
        start = hit - 1;
        for (size_t i = 0; i < count; ++i)
          if (branches[i].width <= s.size() - start &&
              verify<Tagged>(p, s, start, branches[i].pc, out))
            return;
        ++start;
      }
      return;
    }
    if (initial.hi >= 0) {
      while (start < s.size()) {
        start = next_in(s, start, initial);
        if (start == View::npos) return;
        for (size_t j = 0; j < count; ++j)
          if (branches[j].width <= s.size() - start &&
              verify<Tagged>(p, s, start, branches[j].pc, out))
            return;
        ++start;
      }
      return;
    }
    // Limit the lookahead of each branch so repeated short matches of
    // one alternative cannot cause full rescans for an absent sibling.
    for (size_t base = start; base < s.size();) {
      auto stop = base + std::min<size_t>(s.size() - base, 2048);
      size_t at[4];
      for (size_t i = 0; i < count; ++i) at[i] = base;
      for (size_t pos = base; pos < stop;) {
        auto best = stop;
        for (size_t i = 0; i < count; ++i) {
          const auto& b = branches[i];
          if (at[i] <= pos) {
            at[i] = View::npos;
            if (s.size() - pos >= b.width) {
              auto last = std::min(stop - 1, s.size() - b.width);
              auto& f = b.filter;
              if (i && f.byte == branches[0].filter.byte &&
                  f.second == branches[0].filter.second &&
                  f.offset == branches[0].filter.offset &&
                  f.gap == branches[0].filter.gap &&
                  b.width == branches[0].width &&
                  f.middle == branches[0].filter.middle) {
                at[i] = at[0];
                best = std::min(best, at[i]);
                continue;
              }
              auto hit =
                  f.gap == 2 && f.middle >= 0
                      ? triple(s, pos + f.offset, last + f.offset, f.byte,
                               f.middle, f.second)
                      : scan_pair<false>(s, pos + f.offset, last + f.offset,
                                         f.byte, f.second, f.gap);
              if (hit != View::npos) at[i] = hit - f.offset;
            }
          }
          best = std::min(best, at[i]);
        }
        if (best == stop) break;
        for (size_t i = 0; i < count; ++i)
          if (at[i] == best && verify<Tagged>(p, s, best, branches[i].pc, out))
            return;
        pos = best + 1;
      }
      base = stop;
    }
  }
};

}  // namespace rexc::detail

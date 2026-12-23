#pragma once
#include "../base/storage.hh"
#include "byte_heads.hh"
#include "scan_literal.hh"

namespace rexc::detail {

// An instruction contributes its mandatory ASCII byte. A split only
// retains constraints common to both exits. A loop may be skipped.
struct Required {
  int byte = -1, other = -1;
  static constexpr int digits = 128;

  static constexpr int choose(Bits mask) {
    for (int c : base::Array{'@', '#', ':', '/', '=', ';', '!', '-', '.'})
      if (mask.has(c)) return c;
    for (int i = 0; i < 2; ++i)
      if (mask.words[i]) return i * 64 + base::countr_zero(mask.words[i]);
    return mask.has(digits) ? digits : -1;
  }

  // A unique compulsory literal can carry a few adjacent checks. Stop at
  // branches or variable-width scalars. Skipping saves preserves offsets.
  struct Tail {
    // Store only ASCII membership. Non-ASCII guards are never recorded.
    uint64_t sets[4][2]{};
    unsigned count = 0;

    bool accepts(View s, size_t i) const {
      if (s.size() - i < count) return false;
      for (unsigned j = 0; j < count; ++j) {
        auto c = static_cast<unsigned char>(s[i + j]);
        if (c >= 128 || !(sets[j][c / 64] >> (c % 64) & 1)) return false;
      }
      return true;
    }
  };

  Tail a, b;

  constexpr void build(const auto& p, auto interval, auto ascii) {
    if constexpr (requires { p.straight; })
      if (p.straight) return;
    if (p.code.size() > 1024 ||
        (p.names.size() < 2 && p.code[p.entry].op != Op::begin))
      return;
    base::Vec<Bits> needed(p.code.size());
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      auto& mask = needed[i];
      mask = needed[n.b];
      if (n.op == Op::byte) {
        auto [lo, hi] = interval(n.a);
        if (lo >= 0 && lo == hi && lo < 128) mask.set(lo);
        if (lo >= '0' && hi >= lo && hi <= '9') mask.set(digits);
      } else if ((n.op == Op::alt || n.op == Op::lazy) && n.a < i) {
        for (int k = 0; k < 3; ++k) mask.words[k] &= needed[n.a].words[k];
      }
    }
    byte = choose(needed[p.entry]);
    auto split = p.code[p.entry];
    if (byte < 0 && split.op == Op::alt && split.a < p.entry) {
      int a = choose(needed[split.a]), b = choose(needed[split.b]);
      if (a >= 0 && b >= 0 && a < digits && b < digits) {
        byte = a;
        other = b;
      }
    }
    auto extend = [&](Tail& tail, int value) {
      if (value < 0 || value >= digits) return;
      int pc = -1;
      for (auto n : p.code) {
        if (n.op != Op::byte) continue;
        auto [lo, hi] = interval(n.a);
        if (lo != value || hi != value) continue;
        if (pc >= 0) return;
        pc = n.b;
      }
      while (pc > 0 && tail.count < base::size(tail.sets)) {
        auto n = p.code[pc];
        pc = n.b;
        if (n.op == Op::save) continue;
        if (n.op != Op::byte) break;
        if (interval(n.a).hi >= 128) break;
        auto bits = ascii(n.a);
        if (bits.words[2] || bits.words[3]) break;
        base::copy_n(bits.words, 2, tail.sets[tail.count++]);
      }
    };
    extend(a, byte);
    extend(b, other);
    // An anchored delimiter can be common on every viable line.
    // Prefer an interior literal with at least two verified followers.
    if (split.op == Op::begin && !split.a && byte >= 0 && !a.count &&
        p.code.size() <= limit) {
      auto mask = needed[p.entry];
      for (int i = 0; i < 2; ++i)
        for (auto bits = mask.words[i]; bits; bits &= bits - 1) {
          int c = i * 64 + base::countr_zero(bits);
          Tail candidate;
          extend(candidate, c);
          if (candidate.count >= 2 && candidate.count > a.count) {
            a = candidate;
            byte = c;
          }
        }
    }
  }

  bool possible(View s, size_t start) const {
    if (byte < 0) return true;
    if (start >= s.size()) return false;
    if (byte != digits) {
      while (start < s.size()) {
        auto at = other < 0
                      ? s.find(char(byte), start)
                      : scan_pair<true>(s, start, s.size() - 1, byte, other);
        if (at == View::npos) return false;
        if ((s[at] == byte ? a : b).accepts(s, at + 1)) return true;
        start = at + 1;
      }
      return false;
    }
    for (; start < s.size(); ++start)
      if (digit(s[start])) return true;
    return false;
  }
};

// Find the common literal prefix of alternatives, including leading tags.
// This can advance the first search start, never the match end.
struct SharedPrefix {
  char text[32]{};
  size_t length = 0;
  Filter filter;
  unsigned lookahead = 0;
  Bits tail[2];

  bool collect(const Program& p, int pc) {
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, n.a) && collect(p, n.b);
    size_t i = 0;
    for (; pc && i < sizeof(text); pc = n.b) {
      n = p.code[pc];
      if (n.op == Op::save) continue;
      if (n.op != Op::byte) break;
      Interval r(p.sets[n.a]);
      if (r.lo != r.hi || (length && (i >= length || text[i] != char(r.lo))))
        break;
      text[i++] = char(r.lo);
    }
    // Only a single straight prefix has a unique continuation. Arms of
    // a top-level alternation may share bytes but diverge at different PCs.
    if (i >= 3 && p.code[p.entry].op == Op::byte && pc &&
        (p.code[pc].op == Op::alt || p.code[pc].op == Op::lazy))
      lookahead = ByteHeads::project(p, pc, tail[0], tail[1]);
    length = i;
    return i >= 3;
  }

  size_t next(View s, size_t start) const {
    if (s.size() - start < length + lookahead) return View::npos;
    const auto last = s.size() - length - lookahead;
    unsigned gap = 0;
    for (; start <= last; ++start) {
      if (gap) {
        // The literal is common. Pair its last byte with the column that
        // rejected it, keeping overlapping starts and both loads in bounds.
        Starts marker;
        marker.a = static_cast<unsigned char>(text[length - 1]);
        auto i = marker.next_with(s, start + length - 1, last + length,
                                  tail[gap - 1], gap);
        if (i == View::npos) return i;
        start = i + 1 - length;
      } else {
        start = filter.next(s, start, last);
        if (start == View::npos) return start;
      }
      if (s.substr(start, length) != View(text, length)) continue;
      unsigned j = 0;
      while (j < lookahead &&
             tail[j].has(static_cast<unsigned char>(s[start + length + j])))
        ++j;
      if (j == lookahead) return start;
      gap = j + 1;
    }
    return View::npos;
  }
};

}  // namespace rexc::detail

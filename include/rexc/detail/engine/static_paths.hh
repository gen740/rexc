#pragma once
#include "../base/util.hh"
#include "../compiler/static_plan.hh"

namespace rexc::detail {

// For X*Y|Z with complementary Y and Z, the first choice ends
// at the last Y reachable through X (including the first non-X).
// The rest of that window can only produce single-byte Z matches.
struct GreedyWindow {
  int loop = -1, last = -1;

  constexpr explicit GreedyWindow(const auto& p) {
    auto choice = p.code[p.entry];
    if (choice.op != Op::alt) return;
    auto split = p.code[choice.a], fallback = p.code[choice.b];
    if (fallback.op != Op::byte || fallback.b || split.op != Op::alt) return;
    auto body = p.code[split.a], tail = p.code[split.b];
    if (body.op != Op::byte || body.b != choice.a || tail.op != Op::byte ||
        tail.b)
      return;
    auto complement = p.sets[fallback.a];
    complement.invert();
    if (complement == p.sets[tail.a]) {
      loop = body.a;
      last = tail.a;
    }
  }

  constexpr Capture search(const auto& p, View s, size_t start,
                           size_t& resume) const {
    if (start >= s.size()) return {};
    size_t end = start + 1;
    if (start >= resume) {
      resume = start;
      do {
        auto byte = static_cast<unsigned char>(s[resume++]);
        if (p.sets[last].has(byte)) end = resume;
        if (!p.sets[loop].has(byte)) break;
      } while (resume < s.size());
    }
    return s.substr(start, end - start);
  }
};

// Both assertions must be line-local, and the repeated class must
// accept every byte except LF. Keep CR as part of the matched range.
struct WholeLines {
  static constexpr bool eligible(const auto& p) {
    auto begin = p.code[p.entry];
    if (begin.op != Op::begin || !begin.a) return false;
    int pc = begin.b;
    int first = -1;
    if (p.code[pc].op == Op::byte) {
      first = p.code[pc].a;
      pc = p.code[pc].b;
    }
    auto split = p.code[pc];
    if (split.op != Op::alt && split.op != Op::lazy) return false;
    auto body = p.code[split.a], end = p.code[split.b];
    if (body.op != Op::byte || body.b != pc || (first >= 0 && first != body.a) ||
        end.op != Op::end || !end.a || end.b)
      return false;
    Bits set;
    set.set('\n');
    set.invert();
    return p.sets[body.a] == set;
  }

  static constexpr Capture search(View s, size_t pos, bool nonempty) {
    if (pos > s.size()) return {};
    if (pos && s[pos - 1] != '\n') {
      pos = s.find('\n', pos);
      if (pos == View::npos) return {};
      ++pos;
    }
    if (nonempty) {
      while (pos < s.size() && s[pos] == '\n') ++pos;
      if (pos == s.size()) return {};
    }
    return s.substr(pos, s.find('\n', pos) - pos);
  }
};

// Inline a small, finite decision tree. Bound the expanded tree, since
// even a short instruction stream can share a large number of suffixes.
template <auto P>
struct ShortPaths {
  static constexpr auto& p = program<P>;

  static constexpr bool eligible() {
    if (p.straight || p.code.size() > 16 || p.names.size() > 4) return false;
    int cost[16]{};
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      if (n.b >= i) return false;
      cost[i] = 1 + cost[n.b];
      if (n.op == Op::alt || n.op == Op::lazy) {
        if (n.a >= i) return false;
        cost[i] += cost[n.a];
      }
      if (cost[i] > 32) return false;
    }
    return true;
  }

  using Tags = base::Array<size_t, 2 * p.names.size()>;

  template <int PC>
  static constexpr bool step(View s, size_t i, Tags tags, Capture* out) {
    constexpr auto n = p.code[PC];
    if constexpr (!PC) {
      out[0] = s.substr(tags[0], i - tags[0]);
      for (size_t k = 1; k < p.names.size(); ++k)
        if (tags[2 * k] != View::npos)
          out[k] = s.substr(tags[2 * k], tags[2 * k + 1] - tags[2 * k]);
      return true;
    } else if constexpr (n.op == Op::alt || n.op == Op::lazy) {
      return step<n.op == Op::alt ? n.a : n.b>(s, i, tags, out) ||
             step<n.op == Op::alt ? n.b : n.a>(s, i, tags, out);
    } else {
      if constexpr (n.op == Op::byte) {
        if (i == s.size() || !p.sets[n.a].has(static_cast<unsigned char>(s[i])))
          return false;
        ++i;
      } else if constexpr (n.op == Op::save)
        tags[n.a] = i;
      else if constexpr (n.op == Op::begin) {
        if (i && !(n.a && s[i - 1] == '\n')) return false;
      } else if constexpr (n.op == Op::end) {
        if (i != s.size() && !(n.a && s[i] == '\n')) return false;
      } else if constexpr (n.op == Op::boundary) {
        if ((i && word(static_cast<unsigned char>(s[i - 1]))) ==
            (i < s.size() && word(static_cast<unsigned char>(s[i]))))
          return false;
      } else
        static_assert(PC == 0);
      return step<n.b>(s, i, tags, out);
    }
  }

  static constexpr void search(View s, size_t i, Capture* out) {
    Tags tags;
    tags.fill(View::npos);
    for (; i <= s.size() && s.size() - i >= p.min_bytes; ++i) {
      tags[0] = i;
      if (step<p.entry>(s, i, tags, out)) break;
      if constexpr (p.code[p.entry].op == Op::begin && !p.code[p.entry].a) break;
    }
  }
};

// A short anchored record often follows just one path. Keep a fixed
// number of alternatives and tag undo records. An exhausted budget
// transfers the entire match to the ordered NFA with untouched output.
struct RecordPaths {
  static constexpr bool eligible(const auto& p) {
    if (p.names.size() < 3 || p.names.size() > inline_slots ||
        p.code.size() > 96 || p.code[1].op != Op::end || p.code[1].a)
      return false;
    // Exclude nullable cycles. The NFA suppresses revisits at a position.
    unsigned char state[96]{};
    auto visit = [&](auto self, int i) -> bool {
      if (!i || p.code[i].op == Op::byte) return true;
      if (state[i]) return state[i] == 2;
      state[i] = 1;
      auto n = p.code[i];
      if (n.op != Op::save && n.op != Op::alt && n.op != Op::lazy &&
          !(i == 1 && n.op == Op::end))
        return false;
      if (!self(self, n.b) || (n.op != Op::save && i != 1 && !self(self, n.a)))
        return false;
      state[i] = 2;
      return true;
    };
    for (int i = 1; i < p.entry; ++i)
      if (!visit(visit, i)) return false;
    return true;
  }

  static bool search(const auto& p, View s, Capture* out) {
    struct Frame {
      int pc;
      size_t pos;
    };

    Frame stack[96];
    size_t tags[inline_tags];
    base::fill_n(tags, 2 * p.names.size(), View::npos);
    size_t pos = 0, top = 0;
    int pc = p.code[p.entry].b;
    for (int fuel = 1024; fuel && top < base::size(stack); --fuel) {
      if (!pc) {
        out[0] = s.substr(0, pos);
        for (size_t i = 1; i < p.names.size(); ++i)
          if (tags[2 * i] != View::npos)
            out[i] = s.substr(tags[2 * i], tags[2 * i + 1] - tags[2 * i]);
        return true;
      }
      auto n = p.code[pc];
      pc = n.b;
      if (n.op == Op::save) {
        stack[top++] = {-n.a, tags[n.a]};
        tags[n.a] = pos;
      } else if (n.op == Op::alt || n.op == Op::lazy) {
        stack[top++] = {n.op == Op::alt ? n.b : n.a, pos};
        pc = n.op == Op::alt ? n.a : n.b;
      } else if (n.op == Op::byte && pos < s.size() &&
                 p.sets[n.a].has(static_cast<unsigned char>(s[pos]))) {
        ++pos;
      } else if (n.op != Op::end || pos != s.size()) {
        while (top && stack[top - 1].pc < 0) {
          auto f = stack[--top];
          tags[-f.pc] = f.pos;
        }
        if (!top) return true;
        auto f = stack[--top];
        pc = f.pc;
        pos = f.pos;
      }
    }
    return false;
  }
};

}  // namespace rexc::detail

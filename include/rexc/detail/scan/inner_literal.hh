#pragma once
#include "../base/storage.hh"
#include "scan_literal.hh"

namespace rexc::detail {

// Necessary fixed-distance byte pairs. Sample one path, then prove each
// candidate over the entire graph. The sample limit affects selectivity only.
struct InnerLiteral {
  struct Pair {
    int a = -1, b = -1;
    size_t gap = 0;
    int adjacent = -1;
    bool operator==(const Pair&) const = default;

    int cost() const {
      auto rank = [](int c) { return c == ' ' ? 30 : letter_rank(c); };
      return gap ? rank(a) + rank(b) : 60 + rank(a);
    }
  };

  Pair needle;
  Bits prefix;
  Bits repeated;
  size_t radius = 0;
  bool lines = false, bounded = false, unrestricted = false;
  Pair alternate;

  // Bound line transitions from LF to a non-space byte on every path.
  // A single-class cycle can be collapsed to one occurrence when it
  // cannot consume both halves. More complex cycles are ineligible.
  void bound_lines(const Program& p) {
    if (!needle.gap || !alternate.gap || p.code.size() < 64 ||
        p.code.size() > limit)
      return;
    bool loop = false;
    base::Array<int, 2> cost[limit]{};
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      if (n.b >= i || (n.op != Op::alt && n.op != Op::byte)) return;
      int dest = n.b;
      if (n.op == Op::alt && n.a < i) {
        for (int k = 0; k < 2; ++k)
          cost[i][k] = base::max(cost[n.a][k], cost[dest][k]);
        continue;
      }
      if (n.op == Op::alt) {
        loop = true;
        auto body = p.code[n.a];
        if (body.op != Op::byte || body.b != i) return;
        cost[i] = cost[dest];
        n = body;
      }
      auto set = p.sets[n.a];
      bool lf = set.has(10);
      set.words[0] &= ~((1ull << 32) | (31ull << 9));
      bool visible =
          set.words[0] || set.words[1] || set.words[2] || set.words[3];
      if (n.b == i && lf && visible) return;
      for (int k = 0; k < 2; ++k) {
        cost[i][k] = base::max(cost[i][k], cost[dest][0] + (k && visible));
        if (lf) cost[i][k] = base::max(cost[i][k], cost[dest][1]);
      }
    }
    if (!loop) {
      bounded = true;
      radius = p.code.size();
      return;
    }
    if (cost[p.entry][0] > 0 && cost[p.entry][0] <= 32) {
      radius = cost[p.entry][0] + 1;
      lines = true;
    }
  }

  // If the only cycles are single-byte loops, every match consumes at
  // most radius bytes outside their union. Bound both sides of each
  // mandatory pair in that metric, even across arbitrarily long runs.
  void bound(const Program& p) {
    if (!needle.gap || p.code.size() <= limit || p.code.size() > 4096) return;
    size_t bytes = 0;
    for (int pc = 1; pc < int(p.code.size()); ++pc) {
      auto n = p.code[pc];
      if (n.op == Op::begin || n.op == Op::end || n.op == Op::boundary ||
          n.b >= pc)
        return;
      if (n.op == Op::byte) ++bytes;
      if ((n.op == Op::alt || n.op == Op::lazy) && n.a >= pc) {
        auto body = p.code[n.a];
        if (body.op != Op::byte || body.b != pc) return;
        for (int j = 0; j < 4; ++j) repeated.words[j] |= p.sets[body.a].words[j];
      }
    }
    if (!repeated.has(needle.a)) radius = bytes;
  }

  // Both pairs are required on every path. Sample once per iterator,
  // including when its first window contains multiple matches.
  struct Cursor {
    size_t end = 0;
    bool use_alternate = false;
  };

  bool prefer_alternate(View text) const {
    auto sample = text.substr(0, 32768);
    auto count = [&](Pair v) {
      int n = 0;
      for (size_t i = 0; i + v.gap < sample.size() && n < 64;) {
        i = scan_pair<false>(sample, i, sample.size() - 1 - v.gap, v.a, v.b,
                             v.gap);
        if (i == View::npos) break;
        ++n;
        ++i;
      }
      return n;
    };
    return count(alternate) < count(needle);
  }

  template <class F>
  void windows(View text, Cursor& cursor, F visit) const {
    size_t left = 0, right = 0;
    size_t budget = text.size();
    if (!cursor.end && (lines || bounded))
      cursor.use_alternate = prefer_alternate(text);
    const Pair probe = cursor.use_alternate ? alternate : needle;
    // SIMD locates LF, but only the following byte can prove a line
    // transition. Whitespace runs may span multiple physical lines.
    constexpr size_t block = ByteBlock::width;
    auto limited = [&](size_t i) {
      if (lines) {
        if (text[i] != '\n' || i + 1 >= text.size()) return false;
        auto c = text[i + 1];
        return c != ' ' && (c < 9 || c > 13);
      }
      return !repeated.has(static_cast<unsigned char>(text[i]));
    };
    for (size_t pos = 0; text.size() - pos > probe.gap;) {
      auto at = scan_pair<false>(text, pos, text.size() - 1 - probe.gap, probe.a,
                                 probe.b, probe.gap);
      if (at == View::npos) break;
      if (probe.adjacent >= 0 &&
          static_cast<unsigned char>(text[at + 1]) != probe.adjacent) {
        pos = at + 1;
        continue;
      }
      if (bounded) {
        auto lo = at - base::min(at, radius);
        if (lo > right) {
          if (right > left && visit(text.substr(left, right - left))) return;
          left = lo;
        }
        right = at + base::min(text.size() - at, radius);
        if (right == text.size()) break;
        pos = at + 1;
        continue;
      }
      size_t lo = at, hi = at;
      // Dense candidates are cheaper as a single contiguous search.
      // Finish the unreported suffix before spending more than O(n).
      for (size_t n = 0; lo > right && n <= radius;) {
        if (!budget--) {
          visit(text.substr(left));
          return;
        }
        if (lines && lo - right >= block) {
          auto skip = ByteBlock::skip<true>(text.data() + lo - block, 10);
          lo -= skip;
          if (skip == block) continue;
        }
        n += limited(--lo);
      }
      if (lo > right) {
        if (right > left && visit(text.substr(left, right - left))) return;
        left = lo;
      }
      for (size_t n = 0; hi < text.size() && n <= radius;) {
        if (!budget--) {
          visit(text.substr(left));
          return;
        }
        if (lines && text.size() - hi >= block) {
          auto skip = ByteBlock::skip<false>(text.data() + hi, 10);
          hi += skip;
          if (skip == block) continue;
        }
        n += limited(hi++);
      }
      right = base::max(right, hi);
      if (right == text.size()) break;
      pos = at + 1;
    }
    if (right > left) visit(text.substr(left, right - left));
  }

  void build(const Program& p) {
    base::Vec<int> literal;
    literal.reserve(p.sets.size());
    for (auto set : p.sets) {
      Interval v(set);
      literal.push_back(v.lo == v.hi ? v.lo : -1);
    }
    auto enumerate = [&](int pc, auto add) {
      auto n = p.code[pc];
      if (n.op != Op::byte || literal[n.a] < 0) return;
      int a = literal[n.a];
      add(Pair{a});
      size_t gap = 0;
      int adjacent = -1;
      for (int j = n.b; j && gap < 4; j = p.code[j].b) {
        auto next = p.code[j];
        if (next.op == Op::save) continue;
        if (next.op != Op::byte) break;
        ++gap;
        if (gap == 1) adjacent = literal[next.a];
        if (literal[next.a] >= 0)
          add(Pair{a, literal[next.a], gap, gap > 1 ? adjacent : -1});
      }
    };
    Pair choices[64];
    size_t count = 0;
    for (int pc = p.entry; pc && count < 64; pc = p.code[pc].b)
      enumerate(pc, [&](Pair pair) {
        if (count < 64 &&
            base::find(choices, choices + count, pair) == choices + count)
          choices[count++] = pair;
      });
    if (!count) return;
    // A candidate cannot occur at any other leading byte. Most branches
    // in a large alternation never need to enumerate their suffix pairs.
    Bits leads;
    for (size_t i = 0; i < count; ++i) leads.set(choices[i].a);
    base::Vec<uint64_t> necessary(p.code.size());
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      auto& bits = necessary[i];
      bits = necessary[n.b];
      // Forward jumps only enter optional loop bodies.
      if ((n.op == Op::alt || n.op == Op::lazy) && n.a < i)
        bits &= necessary[n.a];
      if (n.op != Op::byte || literal[n.a] < 0 || !leads.has(literal[n.a]))
        continue;
      enumerate(i, [&](Pair pair) {
        auto at = base::find(choices, choices + count, pair);
        if (at != choices + count) bits |= uint64_t{1} << (at - choices);
      });
    }
    for (auto mask = necessary[p.entry]; mask; mask &= mask - 1) {
      auto c = choices[base::countr_zero(mask)];
      if (needle.a < 0 || c.cost() < needle.cost()) needle = c;
    }
    if (needle.a < 0) return;

    for (auto mask = necessary[p.entry]; mask; mask &= mask - 1) {
      auto c = choices[base::countr_zero(mask)];
      if (c.gap && c.a != needle.a &&
          (alternate.a < 0 || c.cost() < alternate.cost()))
        alternate = c;
    }
    bound_lines(p);
    bound(p);
    // Stop every path at its first proven occurrence. Everything before
    // the first textual candidate must lie in this prefix alphabet.
    base::Vec<int> pending;
    pending.reserve(base::min<size_t>(p.code.size(), 32));
    pending.push_back(p.entry);
    base::Vec<unsigned char> visited(p.code.size());
    while (!pending.empty()) {
      int pc = pending.back();
      pending.pop_back();
      if (!pc || visited[pc]) continue;
      visited[pc] = true;
      auto n = p.code[pc];
      if (n.op == Op::byte) {
        bool cut = false;
        enumerate(pc, [&](Pair pair) { cut |= pair == needle; });
        if (cut) continue;
        for (int j = 0; j < 4; ++j) prefix.words[j] |= p.sets[n.a].words[j];
      }
      pending.push_back(n.b);
      if (n.op == Op::alt || n.op == Op::lazy) pending.push_back(n.a);
    }
    unrestricted =
        base::all_of(base::begin(prefix.words), base::end(prefix.words),
                     [](auto bits) { return ~bits == 0; });
  }

  size_t next(View text, size_t start) const {
    if (needle.a < 0) return start;
    if (text.size() - start <= needle.gap) return View::npos;
    size_t at;
    if (needle.gap)
      at = scan_pair<false>(text, start, text.size() - 1 - needle.gap, needle.a,
                            needle.b, needle.gap);
    else
#ifdef REXC_DETAIL_AVX2
      at = Filter::sparse_single(text, start, char(needle.a));
#else
      at = sparse_byte(text, start, char(needle.a));
#endif
    if (at == View::npos) return at;
    // Every preceding byte is admissible. A reverse scan would stop at start.
    if (unrestricted) return start;
    while (at > start && prefix.has(static_cast<unsigned char>(text[at - 1])))
      --at;
    return at;
  }
};

}  // namespace rexc::detail

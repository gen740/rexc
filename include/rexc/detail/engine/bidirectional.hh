#pragma once
#include "../scan/inner_literal.hh"
#include "../scan/triple_keys.hh"
#include "lazy_rows.hh"
#include "run.hh"

namespace rexc::detail {

// Search without tags. The forward frontier keeps Thompson priority: after
// an acceptance only the threads ahead of it may improve the end. At that
// end a reverse, anchored walk finds the earliest possible start.
class Bidirectional : private LazyRows {
  Dfa forward, reverse;
  InnerLiteral inner;
  TripleKeys prefixes;
  std::atomic_flag busy = ATOMIC_FLAG_INIT;
  unsigned char classes[256]{};
  int width = 0;

  // Intrusive adjacency lists for the reverse program.
  struct Edge {
    Id pc;
    int next;
  };

  std::vector<int> heads;
  std::vector<Edge> incoming;
  std::vector<Id> stack, key;
  std::vector<unsigned> seen;
  unsigned epoch = 0;

  void reset(bool locked) {
    if (++epoch == 0) {
      std::fill(seen.begin(), seen.end(), 0);
      ++epoch;
    }
    key.assign(1, locked ? stop : 0);
  }

  template <bool Back>
  void close(const Program& p, Id seed) {
    stack.push_back(seed);
    while (!stack.empty()) {
      Id pc = stack.back();
      stack.pop_back();
      if (seen[pc] == epoch) continue;
      seen[pc] = epoch;
      if constexpr (Back) {
        if (pc == p.entry) key[0] |= hit;
        for (int i = heads[pc]; i != -1; i = incoming[i].next) {
          Id from = incoming[i].pc;
          if (p.code[from].op == Op::byte)
            key.push_back(from);
          else
            stack.push_back(from);
        }
      } else {
        auto n = p.code[pc];
        if (n.op == Op::byte)
          key.push_back(pc);
        else if (n.op == Op::accept) {
          key[0] = hit | stop;
          stack.clear();
          return;
        } else if (n.op == Op::save)
          stack.push_back(n.b);
        else if (n.op == Op::alt || n.op == Op::lazy) {
          stack.push_back(n.op == Op::alt ? n.b : n.a);
          stack.push_back(n.op == Op::alt ? n.a : n.b);
        }
      }
    }
  }

  template <bool Back>
  Row step(const Program& p, Dfa& d, Row state, unsigned char c) {
    auto edge = (state & offset) + classes[c];
    if (Row next = d.edges[edge]) return next;
    return fill<Back>(p, d, state, c, edge);
  }

  template <bool Back>
  [[gnu::noinline]] Row fill(const Program& p, Dfa& d, Row state,
                             unsigned char c, int edge) {
    auto& active = *d.states[(state & offset) / width];
    reset(active[0] & stop);
    for (size_t i = 1; i < active.size(); ++i) {
      auto pc = active[i];
      auto n = p.code[pc];
      if (p.sets[n.a].has(c)) {
        close<Back>(p, Back ? pc : Id(n.b));
        if (!Back && (key[0] & hit)) break;
      }
    }
    if (!Back && !(key[0] & stop)) close<false>(p, p.entry);
    Row next = d.intern(key, width);
    d.edges[edge] = next;
    return next;
  }

 public:
  bool build(const Program& p) {
    // A plain ^ after a mandatory byte is unreachable, even when the
    // winning span is subsequently presented as a standalone input.
    bool begin = false;
    for (auto n : p.code) {
      if (n.op == Op::end || n.op == Op::boundary || (n.op == Op::begin && n.a))
        return false;
      begin |= n.op == Op::begin;
    }
    seen.resize(p.code.size());
    reset(false);
    close<false>(p, p.entry);
    if (begin)
      for (size_t i = 0; i < p.code.size(); ++i)
        if (seen[i] == epoch && p.code[i].op == Op::begin) return false;
    if (key.size() == 1 || (key[0] & hit)) return false;
    auto entry = p.code[p.entry];
    if (entry.op == Op::alt)
      prefixes.ready =
          prefixes.add(p, entry.a, 0) && prefixes.add(p, entry.b, 1);
    inner.build(p);
    // Contiguous columns avoid an O(256 * predicates) refinement
    // when a small number of ranges already describes the alphabet.
    Bits cuts;
    cuts.set(0);
    for (auto& set : p.sets) {
      std::uint64_t carry = 0;
      for (int i = 0; i < 4; ++i) {
        auto v = set.words[i];
        cuts.words[i] |= v ^ ((v << 1) | carry);
        carry = v >> 63;
      }
    }
    int last = 0;
    for (int i = 0; i < 4; ++i)
      for (auto m = cuts.words[i]; m; m &= m - 1) {
        int c = i * 64 + std::countr_zero(m);
        if (c)
          std::fill(classes + last, classes + c,
                    static_cast<unsigned char>(width++));
        last = c;
      }
    std::fill(classes + last, classes + 256,
              static_cast<unsigned char>(width++));
    if (width > 32) width = partition_bytes(classes, p.sets, 256, false, 256);
    forward.initial = forward.intern(key, width);
    return true;
  }

  // Reverse traversal is unnecessary for misses and one-byte matches.
  // Initialize it once on demand under the same lease as row expansion.
  void build_reverse(const Program& p) {
    heads.assign(p.code.size(), -1);
    incoming.clear();
    incoming.reserve(2 * p.code.size());
    for (size_t pc = 1; pc < p.code.size(); ++pc) {
      auto n = p.code[pc];
      auto add = [&](int to) {
        incoming.push_back({Id(pc), heads[to]});
        heads[to] = int(incoming.size() - 1);
      };
      if (n.op != Op::begin) add(n.b);
      if (n.op == Op::alt || n.op == Op::lazy) add(n.a);
    }
    reset(true);
    close<true>(p, 0);
    reverse.initial = reverse.intern(key, width);
  }

  // Readers never wait on the cache.
  // Cache exhaustion falls back once at the current search offset.
  // A window can contain several hits. Drain it before looking for the
  // next disjoint window, even when the mandatory pair is very dense.
  template <class F>
  Capture next(const Program& p, View text, size_t start, size_t& window_end,
               F fallback) {
    Capture out;
    auto scan = [&](View window) {
      // A full cache or a concurrent reader only affects this window.
      if (!search(p, window, 0, out)) out = fallback(window);
      return bool(out);
    };
    if (start < window_end) {
      if (scan(text.substr(start, window_end - start))) return out;
      start = window_end;
    }
    if (!inner.radius || text.size() - start <= 4 * inner.radius)
      scan(text.substr(start));
    else
      inner.windows(text.substr(start), [&](View window) {
        window_end = size_t(window.data() - text.data()) + window.size();
        return scan(window);
      });
    return out;
  }

  // Existence needs no reverse walk. Stop at the first accepting row.
  std::optional<bool> contains(const Program& p, View text) {
    auto i = inner.next(text, 0);
    if (i == View::npos) return false;
    if (busy.test_and_set(std::memory_order_acquire)) return {};
    Lease lease{busy};
    Row state = forward.initial;
    for (; i < text.size(); ++i) {
      if (prefixes.ready && state == forward.initial) {
        i = prefixes.next(text, i);
        if (i == View::npos) break;
      }
      state = step<false>(p, forward, state, text[i]);
      if (!state) return {};
      if (state & accept) return true;
      if (state & terminal) break;
    }
    return false;
  }

  bool search(const Program& p, View text, size_t start, Capture& out) {
    start = inner.next(text, start);
    if (start == View::npos) {
      out.reset();
      return true;
    }
    if (busy.test_and_set(std::memory_order_acquire)) return false;
    Lease lease{busy};
    return walk(p, text, start, out);
  }

  // The forward DFA rejects nullable programs at construction. For counts
  // each winning end is the next start, even with ordered alternatives.
  std::optional<size_t> count(const Program& p, View text) {
    if (busy.test_and_set(std::memory_order_acquire)) return {};
    Lease lease{busy};
    size_t total = 0, start = 0;
    while (start < text.size() && text.size() - start >= p.min_bytes) {
      start = inner.next(text, start);
      if (start == View::npos) break;
      size_t end;
      if (!forward_end(p, text, start, end)) return {};
      if (end == View::npos) break;
      ++total;
      start = end;
    }
    return total;
  }

 private:
  bool forward_end(const Program& p, View text, size_t start, size_t& end) {
    Row state = forward.initial;
    end = View::npos;
    // Short spans seldom amortize prefix or repeated-block detection.
    if (text.size() - start < 16 && !prefixes.ready) {
      for (size_t i = start; i < text.size(); ++i) {
        state = step<false>(p, forward, state, text[i]);
        if (!state) return false;
        if (state & accept) end = i + 1;
        if (state & terminal) break;
      }
      return true;
    }
    for (size_t i = start; i < text.size(); ++i) {
      if (prefixes.ready && state == forward.initial) {
        i = prefixes.next(text, i);
        if (i == View::npos) break;
      }
      Row prev = state;
      state = step<false>(p, forward, state, text[i]);
      if (!state) return false;
      if (state == prev && text.size() - i >= 16 && text[i + 1] == text[i] &&
          text[i + 15] == text[i])
        i += repeated_bytes(text.substr(i), 1) - 1;
      if (state & accept) end = i + 1;
      if (state & terminal) break;
    }
    return true;
  }

  bool walk(const Program& p, View text, size_t start, Capture& out) {
    size_t end;
    if (!forward_end(p, text, start, end)) return false;
    if (end == View::npos) {
      out.reset();
      return true;
    }
    if (end - start == 1 || end - start == p.min_bytes) {
      out = text.substr(start, end - start);
      return true;
    }
    if (!reverse.initial) build_reverse(p);
    Row state = reverse.initial;
    size_t first = View::npos;
    for (size_t i = end; i > start;) {
      Row prev = state;
      state = step<true>(p, reverse, state, text[--i]);
      if (!state) return false;
      if (state == prev && i - start >= 16 && text[i - 1] == text[i] &&
          text[i - 16] == text[i]) {
        while (i - start >= 16 &&
               !std::memcmp(text.data() + i - 16, text.data() + i - 15, 16))
          i -= 16;
        while (i > start && text[i - 1] == text[i]) --i;
      }
      if (state & accept) first = i;
      if (state & terminal) break;
    }
    if (first == View::npos) return false;
    out = text.substr(first, end - first);
    return true;
  }
};

}  // namespace rexc::detail

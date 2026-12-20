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
  int width = 0, stride = 0;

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

  // Prefixed searches can spend most of their time inside a long run.
  // The extra column holds a local skip proof for nonaccepting self-loops.
  // A zero-initialized row has no proof. No DFA transition reads this column.
  struct Loop {
    enum Status : unsigned char { empty, sampled, ready, disabled };

    Status status;
    unsigned char a, b, c;

    void observe(const Program& p, const std::vector<Id>& active,
                 unsigned char byte) {
      if (status == ready || status == disabled) return;
      // All bytes agreeing on every active predicate yield the very same
      // ordered closure, in either direction. Take the union of at most
      // two such classes after observing their actual self-transitions.
      auto differences = [&](unsigned char ch) {
        Bits changed;
        for (size_t k = 1; k < active.size(); ++k) {
          auto set = p.sets[p.code[active[k]].a];
          if (set.has(ch)) set.invert();
          for (int i = 0; i < 4; ++i) changed.words[i] |= set.words[i];
        }
        return changed;
      };
      auto exits = differences(byte);
      if (status == sampled) {
        auto previous = differences(a);
        if (previous == exits) return;
        for (int i = 0; i < 4; ++i) exits.words[i] &= previous.words[i];
      }

      unsigned char stop[3]{};
      size_t n = 0;
      for (unsigned i = 0; i < 4; ++i) {
        for (auto word = exits.words[i]; word; word &= word - 1) {
          if (n == 3) {
            status = status == empty ? sampled : disabled;
            a = byte;
            return;
          }
          stop[n++] = i * 64 + std::countr_zero(word);
        }
      }
      // Duplicates and an extra stop at NUL are always conservative.
      *this = {ready, stop[0], n > 1 ? stop[1] : stop[0],
               n > 2 ? stop[2] : stop[0]};
    }

    template <bool Back>
    size_t skip(View text, size_t pos) const {
      if (status != ready) return pos;
      constexpr size_t block = ByteBlock::width;
      while ((Back ? pos : text.size() - pos) >= block) {
        auto ptr = text.data() + (Back ? pos - block : pos);
        auto n = ByteBlock::skip<Back>(ptr, a, b, c);
        pos = Back ? pos - n : pos + n;
        if (n != block) break;
      }
      return pos;
    }
  };

  template <bool Back>
  [[gnu::noinline]] Row fill(const Program& p, Dfa& d, Row state,
                             unsigned char c, int edge) {
    auto& active = *d.states[(state & offset) / stride];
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
    Row next = d.intern(key, stride);
    if (stride != width && next == state && !(state & (accept | terminal)) &&
        state != d.initial) {
      auto& hint = d.edges[state + width];
      auto loop = std::bit_cast<Loop>(hint);
      loop.observe(p, active, c);
      hint = std::bit_cast<Row>(loop);
    }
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
    // Small graphs rarely fill the cache. Keep their contiguous columns
    // when a row fits in 256 bytes, avoiding a full predicate refinement.
    width = partition_bytes(classes, p.sets, 256, false, 256,
                            p.code.size() > limit ? 32 : 64);
    stride = width;
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (prefixes.ready) ++stride;
#endif
    forward.initial = forward.intern(key, stride);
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
    reverse.initial = reverse.intern(key, stride);
  }

  // Readers never wait on the cache.
  // Cache exhaustion falls back once at the current search offset.
  // A window can contain several hits. Drain it before looking for the
  // next disjoint window, even when the mandatory pair is very dense.
  template <class F>
  Capture next(const Program& p, View text, size_t start,
               InnerLiteral::Cursor& cursor, F fallback) {
    Capture out;
    auto scan = [&](View window) {
      // A full cache or a concurrent reader only affects this window.
      if (!search(p, window, 0, out)) out = fallback(window);
      return bool(out);
    };
    if (start < cursor.end) {
      if (scan(text.substr(start, cursor.end - start))) return out;
      start = cursor.end;
    }
    if (!inner.radius || text.size() - start <= 4 * inner.radius)
      scan(text.substr(start));
    else
      inner.windows(text.substr(start), cursor, [&](View window) {
        cursor.end = size_t(window.data() - text.data()) + window.size();
        return scan(window);
      });
    return out;
  }

 private:
  // For a subject exactly as wide as the shortest match, every byte
  // must participate. Represent each shortest path by one bit. Intersect
  // the masks for independent columns instead of chasing dependent rows.
  std::vector<std::uint64_t> shortest;
  unsigned requests = 0;

  void build_shortest(const Program& p) {
    if (p.min_bytes * width > 8192 || p.min_bytes < 16) return;

    struct Cost {
      unsigned length, paths;
    };

    std::vector<Cost> cost(p.code.size());
    cost[0] = {0, 1};
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      if (n.b >= i) return;
      auto v = cost[n.b];
      if (n.op == Op::byte) ++v.length;
      if (n.op == Op::begin) v.paths = 0;
      if ((n.op == Op::alt || n.op == Op::lazy) && n.a < i) {
        auto left = cost[n.a];
        if (left.length < v.length)
          v = left;
        else if (left.length == v.length)
          v.paths = std::min(65u, v.paths + left.paths);
      }
      cost[i] = v;
    }
    auto root = cost[p.entry];
    if (root.paths < 1 || root.paths > 64 || root.length != p.min_bytes) return;
    // Every loop body consumes a byte or returns to the same split.
    // Taking its exit suffices for all shortest paths.
    unsigned char representative[256];
    for (unsigned c = 0; c < 256; ++c) representative[classes[c]] = c;
    std::vector<std::uint64_t> rows(p.min_bytes * width);
    std::vector<std::uint64_t> paths(p.code.size());
    paths[p.entry] = ~std::uint64_t(0) >> (64 - root.paths);
    for (int i = p.entry; i; --i) {
      auto active = paths[i];
      if (!active) continue;
      auto n = p.code[i];
      if (n.op == Op::byte) {
        auto row = rows.data() + (p.min_bytes - cost[i].length) * width;
        for (int j = 0; j < width; ++j)
          if (p.sets[n.a].has(representative[j])) row[j] |= active;
      } else if ((n.op == Op::alt || n.op == Op::lazy) && n.a < i &&
                 cost[n.a].length == cost[i].length) {
        if (cost[n.b].length != cost[i].length) {
          paths[n.a] |= active;
          continue;
        }
        // Each incoming prefix owns a consecutive block of path bits.
        auto left = cost[n.a].paths;
        if (left == 64) {
          paths[n.a] |= active;
          continue;
        }
        while (active) {
          auto shift = std::countr_zero(active);
          auto mask = (~std::uint64_t(0) >> (64 - cost[i].paths)) << shift;
          auto take = ((std::uint64_t(1) << left) - 1) << shift;
          paths[n.a] |= take;
          paths[n.b] |= mask ^ take;
          active &= ~mask;
        }
        continue;
      }
      paths[n.b] |= active;
    }
    shortest.swap(rows);
  }

 public:
  // At minimum width no intermediate row can accept. Keep plain row
  // offsets on the hot path and test acceptance only on the last byte.
  std::optional<bool> minimum_match(const Program& p, View text) {
    if (text.empty() || text.size() != p.min_bytes) return {};
    if (busy.test_and_set(std::memory_order_acquire)) return {};
    Lease lease{busy};
    if (requests < 8 && ++requests == 8) build_shortest(p);
    if (!shortest.empty()) {
      auto masks = shortest.data();
      std::uint64_t paths = ~std::uint64_t(0);
      for (unsigned char byte : text) {
        paths &= masks[classes[byte]];
        masks += width;
      }
      return paths != 0;
    }
    Row state = forward.initial;
    for (size_t i = 0; i + 1 < text.size(); ++i) {
      auto c = static_cast<unsigned char>(text[i]);
      Row next = forward.edges[state + classes[c]];
      if (!next) {
        next = fill<false>(p, forward, state, c, state + classes[c]);
        if (!next) return {};
      }
      if (next & (terminal | accept)) return bool(next & accept);
      state = next;
    }
    Row last = step<false>(p, forward, state, text.back());
    if (!last) return {};
    return bool(last & accept);
  }

  // Existence needs no reverse walk. Stop at the first accepting row.
  std::optional<bool> contains(const Program& p, View text) {
    auto i = inner.next(text, 0);
    if (i == View::npos) return false;
    if (busy.test_and_set(std::memory_order_acquire)) return {};
    Lease lease{busy};
    Row state = forward.initial;
    // All edges that carry flags terminate this query. The remaining
    // targets can be used directly as the next row base.
    auto walk = [&]<bool Prefixed>() -> std::optional<bool> {
      for (; i < text.size(); ++i) {
        if (Prefixed && state == forward.initial) {
          i = prefixes.next(text, i);
          if (i == View::npos) break;
        }
        auto c = static_cast<unsigned char>(text[i]);
        auto edge = state + classes[c];
        Row next = forward.edges[edge];
        if (next - 1 >= accept - 1) {
          if (!next) next = fill<false>(p, forward, state, c, edge);
          if (!next) return {};
          if (next & (accept | terminal)) return bool(next & accept);
        }
        state = next;
      }
      return false;
    };
    return prefixes.ready ? walk.template operator()<true>()
                          : walk.template operator()<false>();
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
    // Most dense hits are short even when the remaining input is long.
    // Pay for repeated-block detection only after the first cache line.
    if (!prefixes.ready) {
      auto stop_at = start + std::min<size_t>(64, text.size() - start);
      for (size_t i = start; i < stop_at; ++i) {
        auto c = static_cast<unsigned char>(text[i]);
        auto edge = state + classes[c];
        Row next = forward.edges[edge];
        if (next - 1 >= accept - 1) {
          if (!next) next = fill<false>(p, forward, state, c, edge);
          if (!next) return false;
          if (next & accept) end = i + 1;
          if (next & terminal) return true;
          next &= offset;
        }
        state = next;
      }
      if (stop_at == text.size()) return true;
      return walk_rows<false>(p, text, stop_at, end, state);
    }
    return walk_rows<true>(p, text, start, end, state);
  }

  // Keep prefix probes and their cached lookahead out of the general
  // per-byte loop, including capture-heavy scans without a literal head.
  template <bool Prefixed>
  bool walk_rows(const Program& p, View text, size_t start, size_t& end,
                 Row state) {
    for (size_t i = start; i < text.size(); ++i) {
      if (Prefixed && state == forward.initial) {
        i = prefixes.next(text, i);
        if (i == View::npos) break;
      }
      // Follow cached nonaccepting transitions in batches. Stop before
      // a miss or an observable state so the ordinary step handles it.
      if (Prefixed && text.size() - i >= 4 && text[i] != text[i + 1]) {
        const Row* edges = forward.edges.data();
        auto advance = [&](size_t at) {
          auto c = static_cast<unsigned char>(text[at]);
          auto next = edges[state + classes[c]];
          if (!next || (next & (accept | terminal)) || next == forward.initial)
            return false;
          state = next;
          return true;
        };
        auto from = state;
        if (advance(i) && advance(++i) && advance(++i) && advance(++i)) {
          if (stride != width && from == state)
            i = std::bit_cast<Loop>(edges[state + width])
                    .skip<false>(text, i + 1) -
                1;
          continue;
        }
      }
      // Keep plain row offsets on the lookup path. A cached transition
      // carries flags only when accepting or terminating the search.
      auto c = static_cast<unsigned char>(text[i]);
      auto edge = state + classes[c];
      Row next = forward.edges[edge];
      auto skip_run = [&] {
        if (text.size() - i >= 16 && text[i + 1] == text[i] &&
            text[i + 15] == text[i])
          i += repeated_bytes(text.substr(i), 1) - 1;
      };
      if (next - 1 >= accept - 1) {
        if (!next) next = fill<false>(p, forward, state, c, edge);
        if (!next) return false;
        if (next & accept) {
          // Every trip around an accepting loop advances the winning end.
          if ((next & offset) == state) skip_run();
          end = i + 1;
        }
        if (next & terminal) break;
        next &= offset;
      } else if (next == state) {
        skip_run();
      }
      state = next;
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
      if (stride != width && state == prev && !(state & (accept | terminal))) {
        auto loop = std::bit_cast<Loop>(reverse.edges[state + width]);
        i = start + loop.skip<true>(text.substr(start), i - start);
      }
      if (i - start >= 16 && state == prev && text[i - 1] == text[i] &&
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

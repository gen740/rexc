#pragma once
#include <algorithm>
#include <optional>

#include "lazy_rows.hh"

namespace rexc::detail {

// Ordered, untagged DFA for short non-nullable searches. Delay epsilon
// closure until the next symbol is available: assertions can then inspect
// both neighbors, including the distinct end-of-input column.
class CountDfa : private LazyRows {
  static constexpr int eof = 256, width = eof + 1;
  static constexpr Id beginning = 1, newline = 2, is_word = 4;
  std::atomic<bool> sampled{false};
  std::atomic_flag busy = ATOMIC_FLAG_INIT;
  Dfa rows;
  std::vector<Id> todo, key;
  std::vector<unsigned> seen;
  unsigned epoch = 0;
  Row initial[5]{};

  static Id context(int c) {
    return c == '\n' ? newline : word(c) ? is_word : 0;
  }

  template <class Accepts>
  [[gnu::noinline]] Row fill(const Program& p, Row state, int c,
                             Accepts accepts) {
    auto& active = *rows.states[(state & offset) / width];
    if (++epoch == 0) {
      std::fill(seen.begin(), seen.end(), 0);
      ++epoch;
    }
    Id flags = active.front();
    key.assign(1, context(c) | (flags & stop));
    todo.clear();
    if (!(flags & stop)) todo.push_back(p.entry);
    for (size_t i = active.size(); i > 1;) todo.push_back(active[--i]);
    while (!todo.empty()) {
      auto pc = todo.back();
      todo.pop_back();
      if (seen[pc] == epoch) continue;
      seen[pc] = epoch;
      auto n = p.code[pc];
      switch (n.op) {
        case Op::accept:
          key[0] |= hit | stop;
          todo.clear();
          continue;
        case Op::byte:
          if (c != eof && accepts(n.a, c)) key.push_back(n.b);
          continue;
        case Op::lazy:
        case Op::alt:
          todo.push_back(n.op == Op::alt ? n.b : n.a);
          todo.push_back(n.op == Op::alt ? n.a : n.b);
          continue;
        case Op::begin:
          if (!(flags & beginning) && !(n.a && (flags & newline))) continue;
          break;
        case Op::end:
          if (c != eof && !(n.a && c == '\n')) continue;
          break;
        case Op::boundary:
          if (bool(flags & is_word) == word(c)) continue;
          break;
        case Op::save:
          break;
        default:
          return 0;
      }
      todo.push_back(n.b);
    }
    // An unlocked empty frontier restarts at the next byte.
    if (key.size() == 1 && !(key[0] & stop)) key.push_back(p.entry);
    if (rows.states.size() >= 512) return 0;
    auto next = rows.intern(key, width);
    rows.edges[(state & offset) + c] = next;
    return next;
  }

 public:
  // The first traversal stays on the ordinary matcher. Cache construction
  // is useful only when the compiled expression is reused.
  bool reused() {
    if (sampled.load(std::memory_order_relaxed)) return true;
    sampled.store(true, std::memory_order_relaxed);
    return false;
  }

  template <class Accepts>
  std::optional<size_t> count(const Program& p, View text, Accepts accepts) {
    if (!p.min_bytes || text.size() > 256 ||
        busy.test_and_set(std::memory_order_acquire))
      return {};
    Lease lease{busy};
    if (seen.empty()) seen.resize(p.code.size());
    size_t pos = 0, total = 0;
    while (text.size() - pos >= p.min_bytes) {
      Id left =
          pos ? context(static_cast<unsigned char>(text[pos - 1])) : beginning;
      Row& first = initial[left];
      if (!first) {
        key = {left, Id(p.entry)};
        first = rows.intern(key, width);
        if (!first) return {};
      }
      Row state = first;
      size_t end = pos;
      size_t i = pos;
#if defined(REXC_DETAIL_NEON)
      // Unroll hot transitions, resuming at the first cold or accepting edge.
      for (; text.size() - i >= 4;) {
        auto step = [&]() {
          Row next = rows.edges[state + static_cast<unsigned char>(text[i])];
          if (next - 1 >= accept - 1) return false;
          state = next;
          ++i;
          return true;
        };
        if (!step() || !step() || !step() || !step()) break;
      }
#endif
      for (; i <= text.size(); ++i) {
        int c = i == text.size() ? eof : static_cast<unsigned char>(text[i]);
        Row next = rows.edges[state + c];
        // One unsigned comparison handles zero (cold transition) and
        // both flag bits. Ordinary edges are positive row offsets.
        if (next - 1 >= accept - 1) {
          if (!next) next = fill(p, state, c, accepts);
          if (!next) return {};
          if (next & accept) end = i;
          if (next & terminal) break;
          next &= offset;
        }
        state = next;
      }
      if (end == pos) break;
      ++total;
      pos = end;
    }
    return total;
  }
};

}  // namespace rexc::detail

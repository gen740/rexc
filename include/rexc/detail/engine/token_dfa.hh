#pragma once
#include <atomic>
#include <memory>

#include "run.hh"

namespace rexc::detail {

// An ordered alternation of whole-token captures needs just one tag:
// the number of the winning branch. Keep higher priority threads alive
// after acceptance. A later accept in that frontier replaces the span.
struct TokenDfa {
  using Id = std::uint16_t;

  struct Edge {
    Id dest, group;
    unsigned row;
  };

  std::unique_ptr<Edge[]> edges;
  std::array<unsigned char, 256> classes{};
  int width = 0;
  Id start[2]{};
  bool ascii = false;

  struct State {
    std::vector<Id> pcs;
    bool left = false;
    bool operator==(const State&) const = default;
  };

  // State IDs stay fixed for the lifetime of the program. Only the
  // builder touches the frontier and scratch memory. Readers can use
  // any published row without acquiring the builder lock.
  struct Cache {
    std::atomic_flag busy = ATOMIC_FLAG_INIT;
    std::atomic<bool> ready[512]{};
    std::vector<State> states{1};
    Id index[1024]{};
    std::vector<int> seen, bytes, todo;
    std::vector<bool> roots;
    std::vector<Bits> accepted;
    std::vector<State> targets;
    bool boundary = false;
    int generation = 0;
    bool saturated = false;
  };

  std::unique_ptr<Cache> cache;

  Id intern(const State& q) const {
    auto& states = cache->states;
    auto& index = cache->index;
    if (q.pcs.empty()) return 0;
    unsigned hash = q.left;
    for (int pc : q.pcs) hash = hash * 16777619u + pc;
    auto k = hash % 1024;
    while (index[k]) {
      if (states[index[k]] == q) return index[k];
      k = (k + 1) % 1024;
    }
    if (states.size() >= 512) return 0;
    states.push_back(q);
    return index[k] = Id(states.size() - 1);
  }

  bool build(const Program& p, const std::vector<Bits>& sets,
             bool ascii_only = false) {
    if (p.names.size() <= inline_slots || p.code.size() > 4096 ||
        p.code[p.entry].op != Op::alt)
      return false;
    ascii = ascii_only;
    cache = std::make_unique<Cache>();
    auto& todo = cache->todo;
    todo.push_back(p.entry);
    auto& roots = cache->roots;
    roots.resize(p.code.size());
    while (!todo.empty()) {
      int pc = todo.back();
      todo.pop_back();
      auto n = p.code[pc];
      if (n.op == Op::alt && n.a < pc && n.b < pc) {
        todo.push_back(n.a);
        todo.push_back(n.b);
      } else if (n.op == Op::save && !(n.a & 1))
        roots[pc] = true;
      else
        return false;
    }
    for (size_t i = 1; i < p.code.size(); ++i) {
      auto n = p.code[i];
      if (n.op == Op::save && !roots[i] && (!(n.a & 1) || n.b)) return false;
      if (n.op == Op::begin || n.op == Op::end) return false;
    }
    bool boundary = std::any_of(p.code.begin(), p.code.end(),
                                [](Node n) { return n.op == Op::boundary; });
    int alphabet = ascii ? 128 : 256;
    int cols = partition_bytes(classes, sets, alphabet, boundary, 128);
    if (!cols) return false;
    int reps[128];
    for (int c = 0; c < alphabet; ++c) reps[classes[c]] = c;
    width = cols + 1;  // final column is EOF
    start[0] = intern({{Id(p.entry)}, false});
    start[1] = boundary ? intern({{Id(p.entry)}, true}) : start[0];
    // Index accepted columns once per predicate. Most lexer states
    // have only a few outgoing transitions, even in large alphabets.
    auto& accepted = cache->accepted;
    accepted.resize(sets.size());
    for (size_t k = 0; k < sets.size(); ++k)
      for (int j = 0; j < cols; ++j)
        if (sets[k].has(reps[j])) accepted[k].set(j);
    auto& targets = cache->targets;
    targets.resize(cols);
    for (int j = 0; j < cols; ++j) targets[j].left = boundary && word(reps[j]);

    cache->boundary = boundary;
    cache->seen.resize(p.code.size());
    cache->states.reserve(512);
    edges = std::make_unique_for_overwrite<Edge[]>(512 * width);
    // For nonempty tokens the first row has no acceptance to validate.
    // Publish it on demand through the same lock as all other rows.
    if (p.min_bytes) return true;
    return fill(p, start[0]) && (start[1] == start[0] || fill(p, start[1]));
  }

  [[gnu::noinline]] bool fill(const Program& p, Id id) const {
    auto& c = *cache;
    if (c.busy.test_and_set(std::memory_order_acquire)) return false;

    struct Unlock {
      std::atomic_flag& busy;

      ~Unlock() { busy.clear(std::memory_order_release); }
    } unlock{c.busy};

    if (c.ready[id].load(std::memory_order_relaxed)) return true;
    if (c.saturated) return false;
    auto& states = c.states;
    auto& bytes = c.bytes;
    auto& todo = c.todo;
    auto& roots = c.roots;
    auto& targets = c.targets;
    auto& accepted = c.accepted;
    auto& seen = c.seen;
    auto& generation = c.generation;
    auto boundary = c.boundary;
    int cols = width - 1;
    for (auto& target : targets) target.pcs.clear();
    edges[id * width + cols] = {};
    for (bool right : {false, true}) {
      if (right && !boundary) break;
      ++generation;
      bytes.clear();
      todo.assign(states[id].pcs.rbegin(), states[id].pcs.rend());
      Id accept = 0;
      while (!todo.empty()) {
        int pc = todo.back();
        todo.pop_back();
        if (seen[pc] == generation) continue;
        seen[pc] = generation;
        auto n = p.code[pc];
        if (n.op == Op::byte)
          bytes.push_back(pc);
        else if (n.op == Op::alt || n.op == Op::lazy) {
          todo.push_back(n.op == Op::alt ? n.b : n.a);
          todo.push_back(n.op == Op::alt ? n.a : n.b);
        } else if (n.op == Op::boundary) {
          if (states[id].left != right) todo.push_back(n.b);
        } else if (n.op == Op::save) {
          if (roots[pc])
            todo.push_back(n.b);
          else {
            accept = Id(n.a / 2);
            break;
          }
        } else
          return false;
      }
      if ((id == start[0] || id == start[1]) && accept)
        return false;  // Empty tokens use the ordinary iterator.
      if (!right) edges[id * width + cols].group = accept;
      for (int pc : bytes) {
        auto n = p.code[pc];
        auto bits = accepted[n.a];
        for (int w = 0; w < 2; ++w)
          for (auto mask = bits.words[w]; mask; mask &= mask - 1) {
            auto& t = targets[w * 64 + std::countr_zero(mask)];
            if (t.left == right) t.pcs.push_back(Id(n.b));
          }
      }
      for (int j = 0; j < cols; ++j) {
        auto& target = targets[j];
        if (target.left != right) continue;
        auto dest = intern(target);
        if (!dest && !target.pcs.empty()) {
          c.saturated = true;
          return false;
        }
        edges[id * width + j] = {dest, accept, unsigned(dest * width)};
        target.pcs.clear();
      }
    }

    c.ready[id].store(true, std::memory_order_release);
    return true;
  }

  // On a long unresolved partial token return control to the general search
  // exactly once. Limit retries to a constant amount of work per start.
  bool search(const Program& p, View s, size_t pos, Capture& out,
              size_t& group) const {
    group = View::npos;
    for (; pos < s.size(); ++pos) {
      auto prev = pos ? static_cast<unsigned char>(s[pos - 1]) : 0;
      if (ascii && prev >= 128) return false;
      // Without a boundary assertion both start rows are identical.
      auto id = start[0] == start[1] ? start[0] : start[word(prev)];
      unsigned row = id * width;
      size_t i = pos, end = pos;
      for (;; ++i) {
        int col = width - 1;
        if (i < s.size()) {
          auto c = static_cast<unsigned char>(s[i]);
          if (ascii && c >= 128) return false;
          col = classes[c];
        }
        if (!cache->ready[id].load(std::memory_order_acquire) && !fill(p, id))
          return false;
        auto e = edges[row + col];
        if (e.group) {
          end = i;
          group = e.group;
        }
        if (!e.dest) break;
        row = e.row;
        id = e.dest;
      }
      if (end != pos) {
        out = s.substr(pos, end - pos);
        return true;
      }
      if (i - pos > 16) return false;
    }
    out.reset();
    return true;
  }
};

}  // namespace rexc::detail

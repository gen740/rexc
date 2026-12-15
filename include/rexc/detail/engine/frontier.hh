#pragma once
#include <unordered_map>

#include "../scan/entry.hh"

namespace rexc::detail {

// An untagged existence filter for large alternations with assertions.
// Cache only reachable frontiers. The last edge that killed every old
// thread is a safe restart point for the ordered capture machine.
class Frontier {
  using Id = std::uint16_t;
  using Key = std::vector<Id>;
  static constexpr Id reset = 32768, accept = 65535;

  struct Hash {
    size_t operator()(const Key& key) const {
      size_t h = 0;
      for (auto pc : key) h = (h ^ pc) * 16777619;
      return h;
    }
  };

  struct Row {
    const Key* key;
    Id edges[256]{};
  };

  const Program& p;
  const Entry& entry;
  std::unordered_map<Key, Id, Hash> index;
  std::vector<Row> rows{{nullptr}};
  std::vector<unsigned> seen;
  unsigned epoch = 0;
  Key stack, next, transient;
  size_t stored = 0;

  Id intern(Key& key) {
    if (auto it = index.find(key); it != index.end()) return it->second;
    if (rows.size() >= reset - 1 || stored + key.size() > (1u << 20)) {
      transient.swap(key);
      return 0;
    }
    stored += key.size();
    auto it = index.emplace(key, Id(rows.size())).first;
    rows.push_back({&it->first});
    return it->second;
  }

  Id step(const Key& active, unsigned char c) {
    bool boundary = (active[0] == 1) != word(c);
    if (!++epoch) {
      std::fill(seen.begin(), seen.end(), 0);
      ++epoch;
    }
    next.assign(1, word(c) ? 1 : c == '\n' ? 2 : 0);
    for (size_t i = 1; i < active.size(); ++i) {
      stack.push_back(active[i]);
      while (!stack.empty()) {
        auto pc = stack.back();
        stack.pop_back();
        if (seen[pc] == epoch) continue;
        seen[pc] = epoch;
        auto n = p.code[pc];
        switch (n.op) {
          case Op::accept:
            return accept;
          case Op::byte:
            if (p.sets[n.a].has(c)) next.push_back(n.b);
            break;
          case Op::alt:
          case Op::lazy:
            stack.push_back(n.a);
            stack.push_back(n.b);
            break;
          case Op::save:
            stack.push_back(n.b);
            break;
          case Op::boundary:
            if (boundary) stack.push_back(n.b);
            break;
          case Op::begin:
            if (n.a && active[0] == 2) stack.push_back(n.b);
            break;
          case Op::end:
            if (n.a && c == '\n') stack.push_back(n.b);
            break;
          default:
            return accept;
        }
      }
    }
    Id flag = next.size() == 1 ? reset : 0;
    for (auto path : entry.starts[boundary][c])
      next.push_back(p.code[path.pc].b);
    return flag | intern(next);
  }

 public:
  Frontier(const Program& program, const Entry& seed)
      : p(program), entry(seed), seen(p.code.size()) {}

  size_t candidate(View s, size_t pos) {
    // A successful step can leave lower-priority alternatives pending.
    stack.clear();
    size_t from = pos;
    next.assign(1, pos && word(static_cast<unsigned char>(s[pos - 1])) ? 1 : 0);
    Id id = intern(next);
    for (; pos < s.size(); ++pos) {
      auto c = static_cast<unsigned char>(s[pos]);
      Id e = id ? rows[id].edges[c] : 0;
      if (!e) {
        e = step(id ? *rows[id].key : transient, c);
        if (id && (e & ~reset)) rows[id].edges[c] = e;
        if (!e || e == reset) {
          id = 0;
          if (e) from = pos;
          continue;
        }
      }
      if (e == accept) return from;
      if (e & reset) from = pos;
      id = e & ~reset;
    }
    // Only live threads could accept at EOF. Preserve end assertions.
    return (id ? *rows[id].key : transient).size() > 1 ? from : View::npos;
  }
};

}  // namespace rexc::detail

#pragma once
#include "../base/atomic.hh"
#include "../base/storage.hh"
#include "../compiler/program.hh"
#include "state_index.hh"

namespace rexc::detail {

struct LazyRows {
  using Id = uint16_t;
  static constexpr Id hit = 0x4000, stop = 0x8000;
  // Keep PC sets compact. Transition targets carry the precomputed row
  // offset, so only a cache miss needs to recover a state index.
  using Row = uint32_t;
  static constexpr Row accept = 1u << 30, terminal = 1u << 31;
  static constexpr Row offset = accept - 1;
  static_assert(program_limit <= hit);

  struct Hash {
    size_t operator()(const base::Vec<Id>& key) const {
      size_t h = key.size();
      for (Id x : key) h = (h ^ x) * 16777619;
      return h;
    }
  };

  struct Dfa {
    // key[0] records acceptance and whether starting new threads is forbidden.
    StateIndex<base::Vec<Id>, Row, Hash> index;
    base::Vec<const base::Vec<Id>*> states;
    base::Vec<Row> edges;
    size_t stored = 0;
    Row initial = 0;

    Row intern(base::Vec<Id>& key, int width) {
      if (states.empty()) states.push_back(nullptr);
      auto found = index.find(key);
      if (found) return found->id;
      if (states.size() >= 8192 || stored + key.size() > (1u << 20)) return 0;
      Row id = Row(states.size()) * width;
      if (key.front() & hit) id |= accept;
      if (key.size() == 1) id |= terminal;
      if (states.size() == states.capacity()) states.reserve(states.size() * 2);
      edges.resize((states.size() + 1) * width);
      auto entry = index.insert(key, id);
      states.push_back(&entry->key);
      stored += key.size();

      return id;
    }
  };

  struct Lease {
    base::Flag& flag;

    ~Lease() { flag.clear(base::release); }
  };
};

}  // namespace rexc::detail

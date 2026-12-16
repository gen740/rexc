#pragma once
#include <atomic>
#include <unordered_map>

#include "../compiler/program.hh"

namespace rexc::detail {

struct LazyRows {
  using Id = std::uint16_t;
  static constexpr Id hit = 0x4000, stop = 0x8000;
  // Keep PC sets compact. Transition targets carry the precomputed row
  // offset, so only a cache miss needs to recover a state index.
  using Row = std::uint32_t;
  static constexpr Row accept = 1u << 30, terminal = 1u << 31;
  static constexpr Row offset = accept - 1;
  static_assert(program_limit <= hit);

  struct Hash {
    size_t operator()(const std::vector<Id>& key) const {
      size_t h = key.size();
      for (Id x : key) h = (h ^ x) * 16777619;
      return h;
    }
  };

  struct Dfa {
    // key[0] records acceptance and whether starting new threads is forbidden.
    std::unordered_map<std::vector<Id>, Row, Hash> index;
    std::vector<const std::vector<Id>*> states;
    std::vector<Row> edges;
    size_t stored = 0;
    Row initial = 0;

    Row intern(std::vector<Id>& key, int width) {
      if (states.empty()) states.push_back(nullptr);
      auto found = index.find(key);
      if (found != index.end()) return found->second;
      if (states.size() >= 8192 || stored + key.size() > (1u << 20)) return 0;
      Row id = Row(states.size()) * width;
      if (key.front() & hit) id |= accept;
      if (key.size() == 1) id |= terminal;
      if (states.size() == states.capacity()) states.reserve(states.size() * 2);
      edges.resize((states.size() + 1) * width);
      auto entry = index.emplace(key, id).first;
      states.push_back(&entry->first);
      stored += key.size();

      return id;
    }
  };

  struct Lease {
    std::atomic_flag& flag;

    ~Lease() { flag.clear(std::memory_order_release); }
  };
};

}  // namespace rexc::detail

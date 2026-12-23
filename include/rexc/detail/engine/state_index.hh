#pragma once
#include "../base/storage.hh"

namespace rexc::detail {

// Each state owns a vector of active instructions. The execution tables
// borrow these vectors, so rehash only the pointers to them.
template <class Key, class Id, class Hash>
class StateIndex {
  struct Entry {
    Key key;
    Id id;
    size_t hash;
  };

  base::Vec<base::Box<Entry>> slots;
  size_t used = 0;

  static size_t locate(const auto& table, size_t h, const Key& key) {
    auto mask = table.size() - 1;
    size_t i = h & mask;
    while (table[i] && !(table[i]->hash == h && table[i]->key == key))
      i = (i + 1) & mask;
    return i;
  }

 public:
  auto find(const Key& key) const -> const Entry* {
    if (slots.empty()) return nullptr;
    return slots[locate(slots, Hash{}(key), key)].get();
  }

  const Entry* insert(const Key& key, Id id) {
    if (used * 2 >= slots.size()) {
      decltype(slots) next(slots.empty() ? 16 : slots.size() * 2);
      for (auto& item : slots)
        if (item) {
          auto i = locate(next, item->hash, item->key);
          next[i] = base::move(item);
        }
      slots.swap(next);
    }
    auto h = Hash{}(key);
    auto& slot = slots[locate(slots, h, key)];
    if (!slot) {
      slot = base::make_box<Entry>(key, id, h);
      ++used;
    }
    return slot.get();
  }
};

}  // namespace rexc::detail

#pragma once
#include <atomic>
#include <memory>

#include "jit_kernel.hh"
#include "../engine/lazy.hh"

namespace rexc::detail {

// The byte partition is immutable for a program. Cycles with
// the same class sequence can share a kernel, even across independent searches.
struct HotLoops {
  struct Entry {
    Kernel kernel;
    std::uint32_t key;
    unsigned char members[4][256];

    void build(const Program& p, const unsigned char* classes, unsigned length) {
      if (!length || length > std::size(members)) return;
      kernel.begin();
      auto top = kernel.code.size();
      size_t exits[5];
      exits[0] = length == 1 ? kernel.end_check() : kernel.need(length);
      auto first = kernel.code.size();
      for (unsigned j = 0; j < length; ++j) {
        int singleton = -1;
        for (int i = 0; i < 256; ++i) {
          bool member = p.classes[i] == classes[j];
          members[j][i] = member;
          if (member) singleton = singleton == -1 ? i : -2;
        }
        exits[1 + j] = kernel.branch(kernel.predicate(j, singleton));
        kernel.increment();
      }
      kernel.repeat(length == 1 ? first : top);
      for (unsigned j = 0; j <= length; ++j)
        kernel.patch(exits[j], kernel.code.size());
      kernel.finish();
      kernel.publish();
    }
  };

  std::atomic<Entry*> entries[16]{};
  std::atomic<size_t> bytes{};

  ~HotLoops() {
    for (auto& entry : entries) delete entry.load(std::memory_order_relaxed);
  }

  [[gnu::noinline]] size_t skip(const Program& p, const unsigned char* classes,
                                unsigned length, View tail) {
    if (!length || length > 4 || p.width <= 0 || p.width > 64) return 0;
    std::uint32_t key = 1;
    for (unsigned i = 0; i < length; ++i) {
      if (classes[i] >= p.width) return 0;
      key = key * 64 + classes[i];
    }
    auto& slot = entries[(key * 2654435761u) >> 28];
    auto entry = slot.load(std::memory_order_acquire);
    if (!entry) {
      try {
        auto fresh = std::make_unique<Entry>();
        fresh->key = key;
        fresh->build(p, classes, length);
        // Publish a failed attempt too, to avoid retrying a denied mapping.
        if (slot.compare_exchange_strong(entry, fresh.get())) {
          entry = fresh.release();
          if (entry->kernel.image) bytes.fetch_add(entry->kernel.code.size());
        }
      } catch (const std::bad_alloc&) {
        return 0;
      }
    }
    if (entry->key != key || !entry->kernel.image) return 0;
    // An exact byte cycle is cheaper to verify in blocks. Keep the
    // native class verifier for runs containing different equivalent bytes.
    if (tail.size() >= 96 && tail.front() == tail[length * 8]) {
      auto n = repeated_bytes(tail, length);
      if (n >= 64) return n;
    }
    auto bytes = entry->kernel(tail, entry->members[0]);
    // The first failing byte can be inside a cycle. Replay that partial cycle.
    return bytes - bytes % length;
  }
};

}  // namespace rexc::detail

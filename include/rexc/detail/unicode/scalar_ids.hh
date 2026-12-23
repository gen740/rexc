#pragma once
#include "../base/storage.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Map a decoded scalar to the byte-sized ID of its set membership mask.
// A uniform block stores its ID directly. Other blocks share 32-byte
// pages, including uniform pages inside a nonuniform block.
struct ScalarIds {
  static constexpr int block_size = 2048;
  static constexpr int page_size = 32;
  static constexpr int blocks = 0x110000 / block_size;
  static constexpr int stride = block_size / page_size;
  // Block offsets start above the 256 immediate IDs. Offsets and page
  // numbers fit in 16 bits even if the entire alphabet is nonuniform.
  static_assert(blocks >= 256 && blocks * (1 + stride) <= 65536);

  struct Page {
    unsigned char id[page_size];
  };

  base::Box<uint16_t[]> index;
  base::Box<Page[]> pages;

  bool empty() const { return !index; }

  unsigned char operator[](unsigned c) const {
    unsigned slot = index[c / block_size];
    if (slot < 256) return slot;
    unsigned page = index[slot + c % block_size / page_size];
    return pages[page].id[c % page_size];
  }

  // A boundary first toggles a set, then names the class of a run ending
  // here. All offsets, including the exclusive upper bound, fit in 21 bits.
  struct Boundary {
    int at : 24;
    unsigned id : 8;
  };

  static void sort(base::Box<Boundary[]>& events, size_t size) {
    // Avoid radix scratch for a list smaller than the histogram.
    if (size < 128) {
      base::sort(events.get(), events.get() + size,
                 [](Boundary a, Boundary b) { return a.at < b.at; });
      return;
    }
    auto scratch = base::uninitialized<Boundary[]>(size);
    for (int shift : base::Array{0, 7, 14}) {
      auto digit = [shift](Boundary b) { return (b.at >> shift) & 127; };
      unsigned next[128]{};
      for (size_t i = 0; i < size; ++i) ++next[digit(events[i])];
      unsigned sum = 0;
      for (auto& n : next) {
        unsigned start = sum;
        sum += n;
        n = start;
      }
      for (size_t i = 0; i < size; ++i)
        scratch[next[digit(events[i])]++] = events[i];
      base::swap(scratch, events);
    }
  }

  // Count each block or page with an interior change exactly once.
  struct Splits {
    int last = -1;
    size_t count = 0;

    void add(int at, int width) {
      if (at % width && last != at / width) {
        last = at / width;
        ++count;
      }
    }
  };

  // The caller has proved that a final universal alternative covers
  // [0, 0x110000). Leave the table empty if an ID would exceed one byte.
  size_t build(const Alphabet& alphabet, uint32_t (&masks)[256]) {
    size_t size = 0;
    for (const auto& set : alphabet.sets) size += 2 * set.spans.size();
    auto events = base::uninitialized<Boundary[]>(size);
    auto end = events.get();
    for (unsigned i = 0; i < alphabet.sets.size(); ++i)
      for (auto v : alphabet.sets[i].spans) {
        *end++ = {v.lo, i};
        *end++ = {v.hi + 1, i};
      }
    sort(events, size);

    Splits split_blocks, split_pages;
    size_t count = 0, runs = 0;
    unsigned char recent[256]{};
    uint32_t bits = 0;
    int last = 0;
    for (size_t i = 0; i < size; ++i) {
      auto [at, set] = events[i];
      if (last < at) {
        auto& cached = recent[(bits * 2654435761u) >> 24];
        size_t id = cached;
        if (id >= count || masks[id] != bits) {
          id = 0;
          while (id < count && masks[id] != bits) ++id;
          if (id == 256) return 0;
          if (id == count) masks[count++] = bits;
          cached = id;
        }
        // The output never overtakes unread events, even at tied offsets.
        if (runs && events[runs - 1].id == id)
          events[runs - 1].at = at;
        else {
          split_blocks.add(last, block_size);
          split_pages.add(last, page_size);
          events[runs++] = {at, unsigned(id)};
        }
        last = at;
      }
      bits ^= uint32_t{1} << set;
    }
    assign(base::move(events), split_blocks.count, split_pages.count, count);
    return count;
  }

 private:
  void assign(base::Box<Boundary[]> runs, size_t active, size_t mixed,
              size_t classes) {
    index = base::uninitialized<uint16_t[]>(blocks + active * stride);
    auto run = runs.get();
    // Each mixed page and each uniform ID needs at most one page.
    base::Box<Page[]> unique;
    base::Box<uint16_t[]> table;
    size_t slots = 1;
    if (active) unique = base::uninitialized<Page[]>(mixed + classes);
    if (mixed) {
      while (slots < 2 * mixed) slots *= 2;
      table = base::make_box<uint16_t[]>(slots);
    }
    uint16_t uniform[256]{};
    uint16_t count = 0;
    size_t offset = blocks;
    for (int b = 0; b < blocks; ++b) {
      const int limit = (b + 1) * block_size;
      if (run->at >= limit) {
        index[b] = run->id;
        if (run->at == limit) ++run;
        continue;
      }
      index[b] = offset;
      for (int i = b * block_size; i < limit;) {
        const int stop = base::min(limit, int(run->at)) / page_size * page_size;
        if (stop > i) {
          // Intern a uniform page once for the whole run.
          auto& slot = uniform[run->id];
          if (!slot) {
            __builtin_memset(unique[count].id, run->id, page_size);
            slot = ++count;
          }
          int n = (stop - i) / page_size;
          base::fill_n(index.get() + offset, n, slot - 1);
          offset += n;
          i = stop;
          if (run->at == i) ++run;
          continue;
        }

        Page page;
        uint32_t hash = 0;
        const int start = i;
        while (i < start + page_size) {
          int end = base::min(start + page_size, int(run->at));
          __builtin_memset(page.id + (i - start), run->id, end - i);
          hash = (hash * 16777619u) ^ ((i - start) << 8 | run->id);
          i = end;
          if (run->at == i) ++run;
        }
        // Both tables use one-based slots. Hash collisions must compare
        // the entire page before two sets of scalars share storage.
        size_t slot = (hash ^ (hash >> 8)) & (slots - 1);
        while (table[slot] &&
               __builtin_memcmp(unique[table[slot] - 1].id, page.id, page_size))
          slot = (slot + 1) & (slots - 1);
        if (!table[slot]) {
          unique[count] = page;
          table[slot] = ++count;
        }
        index[offset++] = table[slot] - 1;
      }
    }
    runs.reset();
    table.reset();
    if (count) {
      pages = base::uninitialized<Page[]>(count);
      __builtin_memcpy(pages.get(), unique.get(), count * sizeof(Page));
    }
  }
};

}  // namespace rexc::unicode::impl

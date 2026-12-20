#pragma once
#include "../engine/full_rows.hh"
#include "../engine/tagged_rows.hh"
#include "scalar_block.hh"
#include "scalar_utf8.hh"

namespace rexc::unicode::impl {

// Partition the scalar alphabet by the instructions that can consume
// each interval. Uniform pages store a single column instead of 256 IDs.
struct ScalarRows : detail::TaggedRows {
  using Page = std::array<unsigned char, 256>;
  static constexpr int split = 256;
  std::uint16_t pages[0x1100];
  std::vector<Page> partial;
  std::vector<std::uint64_t> uses;
  // One- and two-byte scalars need a single indexed load.
  unsigned char narrow[2048];
  std::vector<ScalarBlock> blocks;
  HotEdges hot;
  detail::FullRows full;
  unsigned uniform = 0;
  bool wide_only = false;
  std::uint64_t count_heads = 0;

  // If the only required scalar is followed by nullable, disjoint
  // repetitions, each occurrence starts exactly one non-overlapping hit.
  // Only count() can ignore the optional trailing scalars.
  static std::uint64_t starts(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    auto head = p.code[p.entry];
    if (head.op != Op::byte || p.names.captures()) return 0;
    auto pc = head.b;
    for (size_t budget = p.code.size(); pc; --budget) {
      auto n = p.code[pc];
      if (!budget || n.op != Op::alt) return 0;
      auto body = p.code[n.a];
      if (body.op != Op::byte || (body.b != pc && body.b != n.b) ||
          !disjoint(a.sets[head.a].spans, a.sets[body.a].spans))
        return 0;
      pc = n.b;
    }
    return std::uint64_t{1} << p.entry;
  }

  std::optional<size_t> count(const detail::Program& p, View s, ScalarRows& t) {
    if (!count_heads) return TaggedRows::count(p, s, t);
    size_t total = 0;
    for (size_t pos = 0; pos < s.size();)
      total += accepts(next(s, pos), count_heads);
    return total;
  }

  [[gnu::noinline]] size_t mixed_run(View s, size_t pos, unsigned column,
                                     size_t& last) const {
    if (s.size() - pos < 512) return pos;
    ScalarAlphabet trie(narrow, column);
    auto data = reinterpret_cast<const unsigned char*>(s.data());
    size_t at = pos;
    for (unsigned i = 0; i < 48; ++i) {
      auto start = at;
      if (next(s, at) != column) return start - pos >= 24 ? start : pos;
      last = start;
      if (data[start] >= 128 &&
          (at == start + 1 || !trie.add(data + start, at - start))) {
        // A large alphabet may not fit in the byte trie. The self-loop
        // still needs only a column test, without per-scalar tag updates.
        while (at < s.size()) {
          auto before = at;
          auto cp = utf8::impl::read(s, at);
          if (cp < 0 || (cp < 2048 ? narrow[cp] : lookup(cp)) != column) {
            at = before;
            break;
          }
          last = before;
        }
        return at - pos >= 24 ? at : pos;
      }
    }
    auto end = trie.skip(s, at);
    last = end - 1;
    while ((data[last] & 192) == 128) --last;
    return end;
  }

  size_t skip(View s, size_t pos, unsigned column, size_t& last, auto same) {
    if (uniform && same(uniform)) {
      Utf8Run wide;
      for (unsigned i = 0; i < 128; ++i)
        if (!same(narrow[i])) wide.reject.set(i);
      auto end = wide.skip(s, pos);
      if (end != pos) {
        last = end - 1;
        while ((s[last] & 192) == 128) --last;
        return end;
      }
    }
    size_t at = pos;
    int cp = utf8::impl::scalar(s, at);
    if (cp < 0) return pos;
    if (cp < 128) return mixed_run(s, pos, column, last);
    auto stride = at - pos;
    for (size_t i = 1; i < 4; ++i) {
      auto prior = at;
      if (at == s.size() || next(s, at) != column) return pos;
      if (at - prior != stride) return mixed_run(s, pos, column, last);
    }
    auto block = std::find_if(blocks.begin(), blocks.end(), [&](const auto& b) {
      return b.column == column && b.first <= cp && cp <= b.last;
    });
    if (block == blocks.end()) {
      if (blocks.size() == 8) return pos;
      blocks.emplace_back(*this, column, cp);
      block = blocks.end() - 1;
    }
    auto end = block->skip(s, pos);
    if (end == pos) return mixed_run(s, pos, column, last);
    last = end - stride;
    return end;
  }

  explicit ScalarRows(const detail::Program& p) : TaggedRows(p) {}

  void assign(int lo, int hi, unsigned id) {
    while (lo < hi) {
      auto& page = pages[lo >> 8];
      int len = std::min(256 - (lo & 255), hi - lo);
      if (len == 256)
        page = id;
      else {
        if (page < split) {
          partial.emplace_back().fill(page);
          page = split + partial.size() - 1;
        }
        std::fill_n(partial[page - split].data() + (lo & 255), len, id);
      }
      lo += len;
    }
  }

  bool build(const detail::Program& p, const Alphabet& alphabet) {
    using Mask = std::uint64_t;
    uses.resize(alphabet.sets.size());
    for (size_t pc = 1; pc < p.code.size(); ++pc) {
      auto n = p.code[pc];
      if (n.op == detail::Op::byte) uses[n.a] |= Mask{1} << pc;
    }
    std::vector<std::pair<int, Mask>> events;
    bool all_wide = true;
    for (size_t i = 0; i < uses.size(); ++i) {
      if (!uses[i]) continue;
      auto& spans = alphabet.sets[i].spans;
      if (!spans.empty() && spans.back().hi >= 128 &&
          (spans.back().hi != 0x10ffff || spans.back().lo > 128))
        all_wide = false;
      if (events.size() + 2 * alphabet.sets[i].spans.size() > 16384)
        return false;
      for (auto interval : alphabet.sets[i].spans) {
        events.emplace_back(interval.lo, uses[i]);
        events.emplace_back(interval.hi + 1, uses[i]);
      }
    }
    std::sort(events.begin(), events.end());
    std::fill_n(pages, std::size(pages), 1);
    Mask bits = 0;
    int last = 0;
    for (auto [at, change] : events) {
      if (bits && at > last) {
        unsigned id = column(bits);
        if (!id) return false;
        assign(last, at, id);
      }
      bits ^= change;
      last = at;
    }
    for (size_t i = 0; i < std::size(narrow); i += 256) {
      auto page = pages[i >> 8];
      if (page < split)
        std::fill_n(narrow + i, 256, page);
      else
        std::copy_n(partial[page - split].data(), 256, narrow + i);
    }
    wide_only = std::all_of(std::begin(narrow), std::end(narrow),
                            [](auto c) { return c == 1; });
    if (wide_only) {
      // Materialize one shared page per uniform column when every
      // consuming predicate excludes the narrow alphabet.
      std::uint16_t shared[256]{};
      for (size_t i = 0; i < 256; ++i) {
        auto& id = pages[i];
        if (id >= split) continue;
        if (!shared[id]) {
          shared[id] = split + partial.size();
          partial.emplace_back().fill(id);
        }
        id = shared[id];
      }
    }
    count_heads = starts(p, alphabet);
    if (all_wide) uniform = lookup(128);
    return true;
  }

  // The forward equivalence classes also answer membership queries
  // for the reverse scan. Both tables are immutable after publication.
  bool contains(const Alphabet& a, int set, int cp) const {
    if (!uses[set]) return a.sets[set].has(cp);
    return cp >= 0 && accepts(cp < 2048 ? narrow[cp] : lookup(cp), uses[set]);
  }

  unsigned lookup(int c) const {
    auto page = pages[c >> 8];
    return page < split ? page : partial[page - split][c & 255];
  }

  [[gnu::always_inline]] unsigned next_wide(View s, size_t& pos) const {
    int cp = utf8::impl::three(s.data() + pos);
    if (cp < 0) return next(s, pos);
    pos += 3;
    return partial[pages[cp >> 8] - split][cp & 255];
  }

  [[gnu::always_inline]] unsigned next(View s, size_t& pos) const {
    auto lead = static_cast<unsigned char>(s[pos]);
    if (lead < 128) {
      ++pos;
      return narrow[lead];
    }
    if constexpr (std::endian::native == std::endian::little) {
      if (lead >= 224 && s.size() - pos >= 4) {
        int cp = utf8::impl::three(s.data() + pos);
        if (cp >= 0) {
          pos += 3;
          return lookup(cp);
        }
      }
    }
    auto cp = utf8::impl::read(s, pos);
    return cp < 0 ? 1 : cp < 2048 ? narrow[cp] : lookup(cp);
  }
};

}  // namespace rexc::unicode::impl

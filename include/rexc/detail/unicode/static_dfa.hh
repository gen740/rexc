#pragma once
#include "static_run.hh"

namespace rexc::unicode::impl {

constexpr bool can_freeze(const auto& g) {
  return !g.mixed && g.names.size() == 1 && g.code.size() <= 64 &&
         !g.ascii.empty() && g.ascii.size() <= 5;
}

// In a tagless whole match only reachability matters. Columns are masks
// of simultaneous scalar predicates, so the same states work on every
// script. Limit both axes before expanding the ordered graph.
template <Literal P>
struct StaticDfa {
  static constexpr auto& g = graph<P>;
  static constexpr unsigned sets = g.ascii.size();
  static constexpr size_t capacity = 48;
  static_assert(can_freeze(g));
  using Mask = std::uint64_t;
  static constexpr int columns = 1 << sets;

  struct State {
    unsigned char edges[128 + columns]{};
    bool accepting = false;
  };

  static constexpr Mask closure(int pc) {
    Mask seen = 0, live = 0;
    auto visit = [&](auto&& self, int i) -> void {
      auto bit = Mask{1} << i;
      if (seen & bit) return;
      seen |= bit;
      auto n = g.code[i];
      switch (n.op) {
        case detail::Op::byte:
          live |= bit;
          break;
        case detail::Op::alt:
        case detail::Op::lazy:
          self(self, n.a);
          self(self, n.b);
          break;
        case detail::Op::accept:
        case detail::Op::end:
          live |= 1;
          break;
        default:
          break;
      }
    };
    visit(visit, pc);
    return live;
  }

  struct Graph {
    State states[capacity]{};
    unsigned size = 0;
    bool countable = false;
  };

  static consteval Graph expand() {
    using detail::Op;
    Graph graph;
    graph.countable = g.minimum > 0;
    Mask tails[g.code.size()]{}, sets_at[5]{};
    for (size_t i = 1; i < g.code.size(); ++i) {
      auto n = g.code[i];
      if (n.op == Op::alt) {
        if (closure(n.a) & 1) graph.countable = false;
      } else if (n.op != Op::byte)
        graph.countable = false;
      if (n.op == Op::byte) {
        sets_at[n.a] |= Mask{1} << i;
        tails[i] = closure(n.b);
      } else if (n.op != Op::alt && n.op != Op::lazy &&
                 !(n.op == Op::begin && i == size_t(g.entry) && !n.a) &&
                 !(n.op == Op::end && !n.a && !n.b))
        return {};
    }
    unsigned alphabet[128]{}, wide = 0;
    for (unsigned j = 0; j < sets; ++j) {
      for (int c = 0; c < 128; ++c)
        if (g.ascii[j].has(c)) alphabet[c] |= 1u << j;
      auto spans = g.intervals(j);
      if (!spans.empty() && spans.back().hi >= 128) wide |= 1u << j;
    }
    unsigned excludes[5]{};
    for (unsigned i = 1; i < sets; ++i)
      for (unsigned j = 0; j < i; ++j)
        if (disjoint(g.intervals(i), g.intervals(j))) excludes[i] |= 1u << j;
    Mask predicates[columns]{};
    bool used[columns]{};
    for (unsigned id : alphabet) used[id] = true;
    for (int id = 1; id < columns; ++id) {
      bool possible = !(id & ~wide);
      for (unsigned j = 1; j < sets; ++j)
        if ((id & (1u << j)) && (id & excludes[j])) possible = false;
      if (possible) used[id] = true;
      for (unsigned j = 0; j < sets; ++j)
        if (id & (1u << j)) predicates[id] |= sets_at[j];
    }
    auto head = g.code[g.entry];
    Mask states[capacity]{0, closure(head.op == Op::begin ? head.b : g.entry)};
    graph.size = 2;
    for (unsigned i = 1; i < graph.size; ++i) {
      auto& state = graph.states[i];
      state.accepting = states[i] & 1;
      if (i > 1 && !state.accepting) graph.countable = false;
      for (int col = 1; col < columns; ++col) {
        if (!used[col]) continue;
        Mask next = 0, bits = states[i] & predicates[col];
        if (bits & (bits - 1)) graph.countable = false;
        for (; bits; bits &= bits - 1) next |= tails[std::countr_zero(bits)];
        unsigned id = 0;
        while (id < graph.size && states[id] != next) ++id;
        if (id == capacity) return {};
        if (id == 1) graph.countable = false;
        if (id == graph.size) states[graph.size++] = next;
        state.edges[128 + col] = id;
      }
      for (int c = 0; c < 128; ++c)
        state.edges[c] = state.edges[128 + alphabet[c]];
    }
    return graph;
  }

  static constexpr auto raw = expand();
  static constexpr auto table = [] {
    std::array<State, raw.size> result{};
    for (size_t i = 0; i < result.size(); ++i) result[i] = raw.states[i];
    return result;
  }();

  template <size_t I>
  static unsigned bit(int cp) {
    constexpr auto spans = g.intervals(I);
    if constexpr (spans.empty() || spans.back().hi < 128)
      return 0;
    else
      return unsigned(StaticRun<P, I>::has(cp)) << I;
  }

  // Collapse all tests on Latin, Greek and Cyrillic two-byte scalars
  // into one column load. Larger code points use the compact set pages.
  static constexpr auto narrow = [] {
    std::array<unsigned char, 2048> pages{};
    for (unsigned i = 0; i < sets; ++i) {
      for (auto [lo, hi] : g.intervals(i)) {
        if (lo >= 2048) break;
        for (int c = std::max(128, lo); c < 2048 && c <= hi; ++c)
          pages[c] |= 1u << i;
      }
    }
    return pages;
  }();
  // With several non-ASCII classes, collapse the BMP into the same
  // masks as the narrow table. Store partial pages only at boundaries.
  static constexpr size_t wide_pages = [] {
    size_t total = 0;
    if (sets < 2) return size_t{0};
    for (unsigned i = 0; i < sets; ++i) {
      auto spans = g.intervals(i);
      if (!spans.empty() && spans.front().lo < 2048) return size_t{0};
      total += partial_pages(spans);
    }
    return total <= 32 ? total : size_t{0};
  }();

  struct Wide {
    unsigned char pages[256]{};
    std::array<std::array<unsigned char, 256>, wide_pages + columns> detail{};
  };

  static constexpr auto wide = [] {
    Wide t;
    if constexpr (wide_pages) {
      size_t used = columns;
      for (int i = 0; i < columns; ++i) t.detail[i].fill(i);
      for (unsigned i = 0; i < sets; ++i) {
        for (auto [lo, hi] : g.intervals(i)) {
          if (lo >= 65536) break;
          for (int page = lo >> 8; page <= std::min(255, hi >> 8); ++page) {
            auto& id = t.pages[page];
            auto start = std::max(0, lo - 256 * page),
                 last = std::min(255, hi - 256 * page);
            if (id < columns && !start && last == 255) {
              id |= 1u << i;
              continue;
            }
            if (id < columns) {
              t.detail[used].fill(id);
              id = used++;
            }
            for (int j = start; j <= last; ++j) t.detail[id][j] |= 1u << i;
          }
        }
      }
    }
    return t;
  }();

  static unsigned column(int cp) {
    if constexpr (wide_pages) {
      if (cp < 65536) {
        unsigned id = wide.pages[cp >> 8];
        return 128 + wide.detail[id][cp & 255];
      }
    }
    if constexpr (sets > 1)
      if (cp < 2048) return 128 + narrow.data()[cp];
    return 128 + [&]<size_t... I>(std::index_sequence<I...>) {
      return (bit<I>(cp) | ...);
    }(std::make_index_sequence<sets>{});
  }

  static constexpr int uniform = [] {
    int mask = 0;
    for (unsigned i = 0; i < sets; ++i) {
      auto spans = g.intervals(i);
      if (spans.empty() || spans.back().hi < 128) continue;
      if (spans.back().hi != 0x10ffff || spans.back().lo > 128) return -1;
      mask |= 1u << i;
    }
    return mask;
  }();

  // Every live noninitial row accepts, a consuming edge always wins
  // over an exit, and there is at most one such edge per scalar. When
  // a run ends, the same scalar can immediately start the next one.
  static size_t count(View s) {
    unsigned id = 0;
    size_t n = 0;
    for (size_t pos = 0; pos < s.size();) {
      int cp = utf8::impl::read(s, pos);
      if (cp < 0) {
        id = 0;
        continue;
      }
      auto col = cp < 128 ? unsigned(cp) : column(cp);
      id = table.data()[id].edges[col];
      if (!id) {
        id = table.data()[1].edges[col];
        n += id != 0;
      }
    }
    return n;
  }

  [[gnu::noinline]] static size_t skip(View s, size_t pos, unsigned id) {
    auto& state = table.data()[id];
    if constexpr (uniform > 0) {
      if (state.edges[128 + uniform] == id) {
        Utf8Run run;
        for (int c = 0; c < 128; ++c)
          if (state.edges[c] != id) run.reject.set(c);
        return run.skip(s, pos);
      }
    }
    if (s.size() - pos < 512) return pos;
    detail::Bits bytes;
    for (int c = 0; c < 128; ++c)
      if (state.edges[c] == id) bytes.set(c);
    ScalarAlphabet a(bytes);
    auto p = reinterpret_cast<const unsigned char*>(s.data());
    size_t at = pos;
    for (int j = 0; j < 48; ++j) {
      auto start = at;
      int cp = utf8::impl::read(s, at);
      if (cp < 0 || state.edges[cp < 128 ? unsigned(cp) : column(cp)] != id)
        return start;
      if (cp >= 128 && !a.add(p + start, at - start)) return at;
    }
    return a.skip(s, at);
  }

  // A pair of ASCII scalars needs only a pair of equivalence classes.
  // Precompute the destination row offsets to avoid dependent multiplies.
  struct Pairs {
    unsigned char ids[128]{}, base[128]{}, samples[8]{};
    unsigned count = 0;
  };

  static constexpr auto classes = [] {
    Pairs result;
    for (unsigned c = 0; c < 128; ++c) {
      unsigned m = 0;
      for (unsigned i = 0; i < sets; ++i)
        if (g.ascii[i].has(c)) m |= 1u << i;
      unsigned j = 0;
      while (j < result.count && result.samples[j] != m) ++j;
      if (j == std::size(result.samples)) return Pairs{};
      if (j == result.count) result.samples[result.count++] = m;
      result.ids[c] = j;
    }
    for (int c = 0; c < 128; ++c)
      result.base[c] = 128 + columns + result.ids[c] * result.count;
    return result;
  }();

  static constexpr unsigned pair_base = 128 + columns;
  static constexpr unsigned stride = pair_base + classes.count * classes.count;
  static_assert(capacity * stride <= 65535);

  static constexpr auto pairs = [] {
    std::array<std::uint16_t, stride * table.size()> next{};
    for (size_t i = 0; i < table.size(); ++i) {
      auto dst = next.data() + i * stride;
      for (unsigned c = 0; c < pair_base; ++c)
        dst[c] = stride * table[i].edges[c];
      for (unsigned a = 0; a < classes.count; ++a) {
        auto first = table[i].edges[128 + classes.samples[a]];
        for (unsigned b = 0; b < classes.count; ++b)
          dst[pair_base + a * classes.count + b] =
              stride * table[first].edges[128 + classes.samples[b]];
      }
    }
    return next;
  }();

  // Pairing two ASCII columns helps when both lanes regularly fit.
  // With few adjacent ASCII bytes the second load mostly duplicates
  // the decoder's work. Sample the input once and use the same table
  // with one column per scalar for that distribution.
  static bool sparse_pairs(View s) {
    if (s.size() < 64) return false;
    std::uint64_t ascii[2];
    std::memcpy(ascii, s.data(), sizeof ascii);
    auto pairs = [](std::uint64_t word) {
      return std::popcount(~(word | (word >> 8)) & 0x0080808080808080ULL);
    };
    return pairs(ascii[0]) + pairs(ascii[1]) <= 3;
  }

  static bool scalars(View s, size_t pos, unsigned row) {
    auto next = pairs.data();
    while (pos < s.size()) {
      auto c = static_cast<unsigned char>(s[pos]);
      if (c < 128) {
        ++pos;
        row = next[row + c];
      } else {
        int cp;
        if (c >= 224 && s.size() - pos >= 4 &&
            (cp = utf8::impl::three(s.data() + pos)) >= 0)
          pos += 3;
        else
          cp = utf8::impl::read(s, pos);
        if (cp < 0) return false;
        row = next[row + column(cp)];
      }
      if (!row) return false;
    }
    return table.data()[row / stride].accepting;
  }

  static bool paired(View s, size_t pos, size_t state) {
    auto data = reinterpret_cast<const unsigned char*>(s.data());
    auto next = pairs.data();
    unsigned row = state * stride;
    if (sparse_pairs(s.substr(pos))) return scalars(s, pos, row);
    while (pos + 1 < s.size()) {
      std::uint16_t bytes;
      std::memcpy(&bytes, data + pos, 2);
      if (!(bytes & 0x8080)) {
        unsigned both = classes.base[bytes & 127] + classes.ids[bytes >> 8];
        row = next[row + both];
        pos += 2;
      } else if (!(bytes & 128)) {
        row = next[row + (bytes & 127)];
        ++pos;
      } else {
        int cp;
        if ((bytes & 0xc0e0) == 0x80c0 && (bytes & 255) >= 194) {
          cp = ((bytes & 31) << 6) | ((bytes >> 8) & 63);
          pos += 2;
        } else {
          cp = utf8::impl::read(s, pos);
          if (cp < 0) return false;
        }
        row = next[row + column(cp)];
      }
      if (!row) return false;
    }
    if (pos < s.size()) {
      if (data[pos] >= 128) return false;
      row = next[row + data[pos]];
    }
    return table.data()[row / stride].accepting;
  }

  static constexpr auto compact = [] {
    std::array<std::uint16_t, columns * table.size()> result{};
    for (size_t i = 0; i < table.size(); ++i)
      for (int j = 0; j < columns; ++j)
        result[columns * i + j] = table[i].edges[128 + j] * columns;
    return result;
  }();

  static bool match(View s) {
    constexpr bool combine = std::endian::native == std::endian::little &&
                             sets >= 2 && uniform < 0 && classes.count > 1;
    size_t id = 1, pos = 0, limit = s.size() >= 160 ? 16 : s.size();
    auto data = reinterpret_cast<const unsigned char*>(s.data());
    if constexpr (combine)
      if (s.size() >= 32 && s.size() < 160 && data[0] < 128)
        return paired(s, 0, 1);
    while (pos < s.size()) {
      if constexpr (wide_pages && std::endian::native == std::endian::little) {
        auto end = std::min(limit, s.size() > 3 ? s.size() - 3 : 0);
        unsigned row = id * columns;
        while (pos < end) {
          auto cp = utf8::impl::three(s.data() + pos);
          if (cp >= 0) {
            pos += 3;
            row = compact[row + wide.detail[wide.pages[cp >> 8]][cp & 255]];
          } else {
            cp = utf8::impl::read(s, pos);
            if (cp < 0) return false;
            row = compact[row + (column(cp) - 128)];
          }
          if (!row) return false;
        }
        id = row / columns;
      }
      while (pos < limit) {
        auto c = data[pos];
        if (c < 128) {
          ++pos;
          id = table.data()[id].edges[c];
        } else {
          int cp = utf8::impl::read(s, pos);
          if (cp < 0) return false;
          id = table.data()[id].edges[column(cp)];
        }
        if (!id) return false;
      }
      if (s.size() - pos < 128) {
        limit = s.size();
        continue;
      }
      auto next = skip(s, pos, id);
      if constexpr (combine) return paired(s, next, id);
      limit = next - pos >= 128 && s.size() - next >= 144 ? next + 16 : s.size();
      pos = next;
    }
    return table.data()[id].accepting;
  }
};

}  // namespace rexc::unicode::impl

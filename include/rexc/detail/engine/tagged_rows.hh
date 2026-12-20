#pragma once
#include <memory>
#include <mutex>

#include "../api/range.hh"
#include "lazy_rows.hh"
#include "run.hh"
#include "tagged_loops.hh"

namespace rexc::detail {

// A state records ordered instructions and the identities of their live
// capture boundaries. All saves on one edge see the same input offset.
// Keep old offsets in place and allocate at most one register per edge.
class TaggedRows : private LazyRows {
  using Mask = std::uint64_t;
  static constexpr Id saved = 64, absent = 0, here = 1, first = 2;
  static constexpr Row row_mask = 0xffff, write_shift = 16;
  static constexpr int columns = 65, max_states = 256;
  static_assert(columns * max_states <= row_mask);
  static constexpr size_t max_tags = 8;
  using Tags = std::array<Id, max_tags>;
  std::atomic_flag busy = ATOMIC_FLAG_INIT;
  Dfa rows;
  Row starts[3]{};
  std::vector<Id> key;
  size_t tags = 0;
  int entry = 0;
  bool anchored = false, exhausted = false;

  // Column zero means EOF. Column one matches no predicates, including
  // malformed input bytes in scalar mode.
  Mask predicates[columns]{};
  int width = 2;
  TaggedLoops line;

  // A loop may write a tag on every transition. Only identical edges
  // (destination AND written register) can share a skip mask. Missing
  // transitions are treated as stops until the regular walk fills them.
  struct Loop {
    Row edge = 0;
    ClassRun bytes;
  };

  unsigned char ascii[128], loop_ids[max_states]{};
  std::vector<Loop> loops;

  [[gnu::noinline]] size_t skip_loop(View s, size_t pos, Row row, size_t* regs,
                                     auto& table) {
    auto c = static_cast<unsigned char>(s[pos]);
    if (c >= 128) {
      if constexpr (requires { table.uniform; }) {
        auto next = pos;
        auto col = table.next(s, next);
        auto edge = rows.edges[row + col];
        if (next > pos + 1 && (edge & (terminal | row_mask)) == row) {
          auto last = pos;
          auto end = table.skip(s, pos, col, last, [&](auto id) {
            return rows.edges[row + id] == edge;
          });
          if (end != pos) regs[(edge >> write_shift) & 63] = last;
          return end;
        }
      }
      return pos;
    }
    auto edge = rows.edges[row + ascii[c]];
    if ((edge & (terminal | row_mask)) != row) return pos;
    auto& index = loop_ids[row / width];
    if (!index) {
      Loop loop;
      loop.edge = edge;
      for (unsigned i = 0; i < 128; ++i)
        if (rows.edges[row + ascii[i]] == edge)
          loop.bytes.masks[i & 15] |= 1u << (i >> 4);
      loops.push_back(loop);
      index = static_cast<unsigned char>(loops.size());
    }
    const auto& loop = loops[index - 1];
    if (loop.edge != edge) return pos;
    auto end = loop.bytes.skip_blocks(s, pos);
    if (end != pos)
      regs[(edge >> write_shift) & 63] = end - 1;
    else if constexpr (requires { table.uniform; }) {
      auto last = pos;
      end = table.skip(s, pos, ascii[c], last,
                       [&](auto id) { return rows.edges[row + id] == edge; });
      if (end != pos) regs[(edge >> write_shift) & 63] = last;
    }
    return end;
  }

  Row intern() {
    if (rows.states.size() >= max_states) return 0;
    return rows.intern(key, width) & offset;
  }

  [[gnu::noinline]] Row initial(Mode mode) {
    key.assign(1, Id(mode));
    if (mode != Mode::search) {
      key.push_back(Id(entry));
      key.push_back(first);
      key.resize(2 + tags, absent);
    }
    return starts[int(mode)] = intern();
  }

  [[gnu::noinline]] Row fill(const Program& p, Mode mode, Row row,
                             unsigned col) {
    const auto& active = *rows.states[row / width];
    const Mask matches = predicates[col];
    Mask seen = 0, live = 3;  // reserve absent and here
    bool stopped = false;
    key.assign(1, Id(mode));
    auto append = [&](int pc, const Tags& source) {
      key.push_back(Id(pc));
      for (size_t j = 0; j < tags; ++j) {
        live |= Mask{1} << source[j];
        key.push_back(source[j]);
      }
    };
    auto visit = [&](auto&& self, int pc, Tags& regs) -> void {
      if (pc == saved) {
        append(saved, regs);
        stopped = true;
        return;
      }
      Mask bit = Mask{1} << pc;
      if (seen & bit) return;
      seen |= bit;
      auto n = p.code[pc];
      switch (n.op) {
        case Op::byte:
          if (matches & bit) append(n.b, regs);
          break;
        case Op::save: {
          auto old = regs[n.a];
          regs[n.a] = here;
          self(self, n.b, regs);
          regs[n.a] = old;
          break;
        }
        case Op::alt:
        case Op::lazy:
          self(self, n.op == Op::alt ? n.a : n.b, regs);
          if (!stopped) self(self, n.op == Op::alt ? n.b : n.a, regs);
          break;
        case Op::end:
          if (!col) self(self, n.b, regs);
          break;
        case Op::accept:
          if (!col || mode != Mode::full) {
            regs[1] = here;
            append(saved, regs);
            stopped = true;
          }
          break;
        default:
          break;  // rejected by supports()
      }
    };
    for (size_t i = 1; i < active.size() && !stopped; i += tags + 1) {
      Tags regs{};
      std::copy_n(active.data() + i + 1, tags, regs.begin());
      visit(visit, active[i], regs);
    }
    if (mode == Mode::search && !stopped) {
      Tags regs{here};
      visit(visit, entry, regs);
    }

    // An accepted path waits behind the paths that can still improve it.
    // A later success replaces it. Its presence blocks new search starts.
    bool hit_only = key.size() > 1 && key[1] == saved;
    bool dead = key.size() == 1 && (mode != Mode::search || !col);
    Row write = here;  // unused register when there is no new boundary
    for (size_t i = 1; i < key.size(); i += tags + 1)
      for (size_t j = i + 1; j <= i + tags; ++j)
        if (key[j] == here) {
          if (write == here) {
            if (live == ~Mask{}) return 0;
            write = std::countr_one(live);
          }
          key[j] = Id(write);
        }
    auto dest = intern();
    if (!dest) return 0;
    return rows.edges[row + col] = dest | (write << write_shift) |
                                   (hit_only ? terminal | accept
                                    : dead   ? terminal
                                             : 0);
  }

 public:
  // Keep a read-only route through the most common anchored edges. Each
  // published cell is self-contained and only changes from unknown to its
  // permanent value. Readers never follow pointers into the mutable DFA.
  struct HotEdges {
    static constexpr unsigned short done = 0x8000, success = 0x4000,
                                    wrote = 0x2000;
    static constexpr unsigned capacity = 512;
    std::atomic<unsigned short> cells[capacity]{};

    std::atomic<unsigned short> search_start{};

    // A search can have several competing starts. Preserve the identities
    // of the live offsets instead of treating the last start as the winner.
    // Row IDs include the mode. Search and anchored cells never alias.
    void remember_search(Row pos, Row edge, int width, const Dfa& rows) {
      if (pos >= capacity) return;
      auto dest = edge & row_mask;
      unsigned write = (edge >> write_shift) & 63;
      if (write >= 8 || dest + width > capacity) return;
      unsigned word = dest | (write << 9);
      if (edge & terminal) {
        word = done;
        if (edge & accept) {
          auto ids = rows.states[dest / width]->data() + 2;
          auto reg = [&](Id id) { return id == write ? here : id; };
          if (reg(ids[0]) >= 8 || reg(ids[1]) >= 8) return;
          word |= success | (reg(ids[0]) << 3) | reg(ids[1]);
        }
      }
      cells[pos].store(word, std::memory_order_relaxed);
    }

    template <class Table>
    [[gnu::always_inline]] bool search(View s, Capture& hit,
                                       const Table& table) const {
      unsigned row = search_start.load(std::memory_order_relaxed);
      if (!row) return false;
      size_t regs[8], pos = 0;
      while (pos < 64) {
        auto start = pos;
        auto col = pos == s.size() ? 0 : table.next(s, pos);
        auto edge = cells[row + col].load(std::memory_order_relaxed);
        if (!edge) return false;
        if (edge & done) {
          if (edge & success) {
            regs[here] = start;
            auto lo = regs[edge >> 3 & 7], hi = regs[edge & 7];
            hit = s.substr(lo, hi - lo);
          }
          return true;
        }
        regs[edge >> 9] = start;
        row = edge & (capacity - 1);
      }
      return false;
    }

    void remember(Mode mode, Row pos, Row edge, int width) {
      if (pos >= capacity) return;
      auto dest = edge & row_mask;
      if (!(edge & terminal) && dest + width > capacity) return;
      unsigned word =
          edge & terminal ? done | ((edge & accept) ? success : 0) : dest;
      if (mode == Mode::prefix && ((edge >> write_shift) & 63) != here)
        word |= wrote;
      cells[pos].store(word, std::memory_order_relaxed);
    }

    void enable(Mode mode, Row initial, int width) {
      // Row zero is reserved, leaving two cells for the initial offsets.
      if (initial + width <= capacity) {
        auto& cell = mode == Mode::search ? search_start : cells[unsigned(mode)];
        cell.store(initial, std::memory_order_relaxed);
      }
    }

    template <class Table>
    [[gnu::always_inline]] bool probe(View s, Mode mode, Capture& hit,
                                      const Table& table) const {
      unsigned row = cells[unsigned(mode)].load(std::memory_order_relaxed);
      size_t pos = 0, end = 0;
      while (row) {
        // Longer walks benefit from the block skippers. A prefix can
        // finish early even when the underlying view is very large.
        if (mode == Mode::prefix && pos >= 192) return false;
        auto at = pos;
        auto col = pos == s.size() ? 0 : table.next(s, pos);
        row = cells[row + col].load(std::memory_order_relaxed);
        if (mode == Mode::prefix && (row & wrote)) {
          end = at;
          row &= ~wrote;
        }
        if (row & done) {
          if (row & success) hit = mode == Mode::full ? s : s.substr(0, end);
          return true;
        }
      }
      return false;
    }
  };

  static bool supports(const Program& p) {
    if (p.code.empty() || p.code.front().op != Op::accept ||
        p.code.size() > saved || p.names.size() * 2 > max_tags || !p.min_bytes ||
        p.straight)
      return false;
    for (size_t i = 0; i < p.code.size(); ++i) {
      auto n = p.code[i];
      if (n.op == Op::byte || n.op == Op::accept || n.op == Op::alt ||
          n.op == Op::lazy ||
          (n.op == Op::save && valid_tag(n.a, p.names.size())) ||
          (n.op == Op::end && !n.a) ||
          (n.op == Op::begin && !n.a && int(i) == p.entry))
        continue;
      return false;
    }
    return true;
  }

  explicit TaggedRows(const Program& p)
      : tags(p.names.size() * 2), entry(p.entry) {
    anchored = p.code[entry].op == Op::begin;
    if (anchored) entry = p.code[entry].b;
  }

  bool accepts(unsigned col, Mask instructions) const {
    return predicates[col] & instructions;
  }

  unsigned column(Mask mask) {
    for (int i = 1; i < width; ++i)
      if (predicates[i] == mask) return i;
    if (width == columns) return 0;
    predicates[width] = mask;
    return width++;
  }

  // A greedy byte loop at the front of a row outranks every exit
  // and every later start. Try its longest ASCII blocks without tracking
  // lower-priority paths. The ordinary walk retries once on failure.
  template <class Next>
  void prepare(const Program& p, Next next) {
    Mask wide = ~Mask{};
    for (int c = 0; c < 128; ++c) {
      char ch = char(c);
      size_t at = 0;
      ascii[c] = next(View(&ch, 1), at);
      if (c != '\n') wide &= predicates[ascii[c]];
    }
    line.build(p, wide, [&](unsigned c) { return predicates[ascii[c]]; });
  }

  [[gnu::noinline]] bool try_loop(View s, size_t& pos, Row& row, Mode& mode) {
    const auto& active = *rows.states[row / width];
    if (active.size() < 2 || active[1] == saved) return false;
    auto first = Mask{1} << active[1];
    size_t end = pos;
    if (line.lazy & first) {
      // A reluctant loop must not skip even the first possible exit.
      end = line.quiet.skip_blocks(s, pos);
    } else if (line.greedy & first) {
      end = line.greedy_end(s, pos);
    }
    if (end - pos < 96) return false;
    auto scoped = mode == Mode::search ? Mode::prefix : mode;
    key.assign(active.begin(), active.begin() + 2 + tags);
    key.front() = Id(scoped);
    auto id = intern();
    if (!id) return false;
    row = id;
    pos = end;
    mode = scoped;
    return true;
  }

  // Follow only cached edges. If the same state returns on a complete
  // period, all its register IDs also return. Only the last write to
  // each register in the final copy can affect a later capture.
  template <class Next>
  [[gnu::noinline]] size_t cycle(View s, size_t pos, Row row, size_t* regs,
                                 Next& table) const {
    // The row can repeat on a longer block than a single UTF-8 scalar.
    // Reject nonperiodic regions before walking any additional states.
    size_t period = prefix_period(s.substr(pos));
    if (!period) return pos;
    Row state = row;
    unsigned writes[64];
    size_t n = 0;
    while (n < 64) {
      size_t at = pos + n;
      auto code = table.next(s, at);
      // An invalid encoding can depend on a byte outside the period.
      if (at == pos + n + 1 && code == 1 &&
          static_cast<unsigned char>(s[pos + n]) >= 128)
        return pos;
      auto edge = rows.edges[state + code];
      if (!edge || (edge & terminal)) return pos;
      writes[n] = (edge >> write_shift);
      auto delta = at - pos;
      if (delta > 64) return pos;
      while (++n < delta) writes[n] = here;
      state = edge & row_mask;
      if (state == row && !(n % period)) {
        size_t length = repeated_bytes(s.substr(pos), n);
        if (length < 2 * n) return pos;
        for (size_t i = 0; i < n; ++i) regs[writes[i]] = pos + length - n + i;
        return pos + length;
      }
    }
    return pos;
  }

  template <class Next>
  bool run(const Program& p, View s, Mode mode, size_t pos, Capture* out,
           Next& table) {
    if (mode == Mode::search && anchored) {
      if (pos) return true;
      mode = Mode::prefix;
    }
    if (busy.test_and_set(std::memory_order_acquire)) return false;
    Lease lease{busy};
    if (exhausted) return false;
    return walk(p, s, mode, pos, out, table);
  }

  template <class Next>
  std::optional<size_t> count(const Program& p, View s, Next& table) {
    if (tags != 2 || anchored || busy.test_and_set(std::memory_order_acquire))
      return {};
    Lease lease{busy};
    if (exhausted) return {};
    if (auto n = prefix_period(s)) return dense_count<true>(p, s, table, n);
    return dense_count<false>(p, s, table, 0);
  }

 private:
  template <bool Periodic, class Next>
  std::optional<size_t> dense_count(const Program& p, View s, Next& table,
                                    size_t period) {
    // For dense matches the terminal edge often sees the first scalar
    // of the next search. Reuse its column, without rebuilding a span.
    constexpr auto mode = Mode::search;
    auto origin = starts[int(mode)];
    if (!origin) origin = initial(mode);
    if (!origin) return {};
    auto row = origin;
    size_t regs[64], total = 0, start = 0, pos = 0;
    size_t first_stop = 0;
    constexpr size_t dense = 128;
    while (s.size() - start >= p.min_bytes) {
      if (pos - start >= dense) {
        // Switch back to block scanning once the hits become sparse.
        auto tail = count_nonempty(
            s.substr(start), p.min_bytes, [&](size_t from, Capture& result) {
              return walk(p, s, mode, start + from, &result, table);
            });
        if (!tail) return {};
        return total + *tail;
      }
      size_t at = pos;
      unsigned col = pos == s.size() ? 0 : table.next(s, pos);
      auto edge = rows.edges[row + col];
      if (!edge && !(edge = fill(p, mode, row, col))) return {};
      regs[(edge >> write_shift) & 63] = at;
      row = edge & row_mask;
      if (!(edge & terminal)) continue;
      if (!(edge & accept)) break;
      start = regs[(*rows.states[row / width])[3]];
      ++total;
      row = origin;
      // Identical input from one restart to another produces the same
      // sequence of dense hits. Leave enough verified bytes for every
      // lookahead, including a four-byte scalar at the last transition.
      if constexpr (Periodic) {
        if (total == 1)
          first_stop = start;
        else if (period && (start - first_stop) % period == 0) {
          size_t stride = start - first_stop;
          size_t length = repeated_bytes(s.substr(first_stop), stride);
          period = 0;
          if (length > stride + dense + 4) {
            auto copies = (length - stride - dense - 4) / stride;
            total += copies * (total - 1);
            start += copies * stride;
            pos = start;
            continue;
          }
        }
      }
      if (start == at && col) {
        auto next = rows.edges[origin + col];
        // A nonempty pattern cannot accept its first edge.
        if (next && !(next & terminal)) {
          regs[(next >> write_shift) & 63] = at;
          row = next & row_mask;
          continue;
        }
      }
      pos = start;
    }
    return total;
  }

  template <class Next>
  bool walk(const Program& p, View s, Mode mode, size_t pos, Capture* out,
            Next& table) {
    size_t regs[64];
    regs[absent] = View::npos;
    regs[first] = pos;
    auto row = starts[int(mode)];
    if (!row) row = initial(mode);
    size_t start = pos;
    auto original = mode;
    bool trial = false;
    size_t probe = pos + 64;
    while (row) {
      if (pos >= probe && s.size() - pos >= 128) {
        auto to = cycle(s, pos, row, regs, table);
        // Never rescan the tail for successive find_all calls. The
        // one-time reverse bound is also unnecessary on periodic input.
        if (to == pos && !start && probe == 64 && line.bounded &&
            mode != Mode::full) {
          auto end = line.limit(s);
          if (end < p.min_bytes) return true;
          s = s.substr(0, end);
          if (end < pos) {
            row = starts[int(mode)];
            pos = regs[first] = 0;
            probe = View::npos;
            continue;
          }
          if (end - pos < 128) {
            probe = View::npos;
            continue;
          }
        }
        if (to == pos) to = skip_loop(s, pos, row, regs, table);
        bool skipped = to != pos;
        if constexpr (requires { table.full; }) {
          if (!skipped && mode == Mode::full && tags == 2 && probe == 64 &&
              s.size() >= 256) {
            auto result = table.full.run(s, pos, row, width, table,
                                         rows.states.size(), [&](size_t index) {
                                           auto edge = rows.edges[index];
                                           if (edge & terminal)
                                             return (edge & accept) ? -1 : -2;
                                           return int((edge & row_mask) / width);
                                         });
            if (result) {
              if (*result) out[0] = s;
              return true;
            }
            to = pos;
          }
        }
        if (!skipped && (line.greedy | line.lazy) && !trial &&
            probe == start + 64 && s.size() - pos >= 128)
          trial = try_loop(s, pos, row, mode);
        else
          pos = to;
        probe = pos + (skipped ? 32 : 512);
      }
      size_t at = pos;
      unsigned col = pos == s.size() ? 0 : table.next(s, pos);
      Row edge = rows.edges[row + col];
      if (!edge) {
        edge = fill(p, mode, row, col);
        if (!edge) break;
        if constexpr (requires { table.hot; })
          if (tags == 2) {
            if (mode == Mode::search)
              table.hot.remember_search(row + col, edge, width, rows);
            else
              table.hot.remember(mode, row + col, edge, width);
          }
      }
      regs[(edge >> write_shift) & 63] = at;
      row = edge & row_mask;
      if (!(edge & terminal)) continue;
      if (trial && !(edge & accept)) {
        mode = original;
        row = starts[int(mode)];
        pos = regs[first] = start;
        probe = View::npos;
        trial = false;
        continue;
      }
      if constexpr (requires { table.hot; })
        if (tags == 2 && at < (mode == Mode::search ? 64 : 192) && !trial)
          table.hot.enable(mode, starts[int(mode)], width);
      if (edge & accept) {
        const auto* ids = rows.states[row / width]->data() + 2;
        for (size_t j = 0; j < tags; j += 2) {
          auto lo = regs[ids[j]], hi = regs[ids[j + 1]];
          if (hi != View::npos && lo <= hi) out[j / 2] = s.substr(lo, hi - lo);
        }
      }
      return true;
    }
    exhausted = true;
    return false;
  }
};

struct ByteRows : TaggedRows {
  unsigned char columns[256];

  explicit ByteRows(const Program& p) : TaggedRows(p) {}

  bool build(const Program& p) {
    for (unsigned c = 0; c < 256; ++c) {
      std::uint64_t mask = 0;
      for (size_t i = 1; i < p.code.size(); ++i) {
        auto n = p.code[i];
        if (n.op == Op::byte && p.sets[n.a].has(c))
          mask |= std::uint64_t{1} << i;
      }
      auto id = column(mask);
      if (!id) return false;
      columns[c] = id;
    }
    return true;
  }

  unsigned next(View s, size_t& pos) const {
    return columns[static_cast<unsigned char>(s[pos++])];
  }
};

template <class Table>
struct DeferredRows {
  mutable std::atomic_flag sampled = ATOMIC_FLAG_INIT;
  mutable std::atomic<Table*> direct{nullptr};
  mutable std::once_flag once;
  mutable std::unique_ptr<Table> cache;

  Table* loaded() const { return direct.load(std::memory_order_acquire); }

  Table* get(const Program& p, size_t bytes, const auto&... args) const {
    if (auto table = loaded()) return table;
    // Avoid building a table for a single short call.
    if (!sampled.test(std::memory_order_relaxed) &&
        !sampled.test_and_set(std::memory_order_relaxed) && bytes < 512)
      return nullptr;
    std::call_once(once, [&] {
      if (!TaggedRows::supports(p)) return;
      auto table = std::make_unique<Table>(p);
      if (!table->build(p, args...)) return;
      table->prepare(p,
                     [&](View text, size_t& i) { return table->next(text, i); });
      cache = std::move(table);
      if (!p.names.captures())
        direct.store(cache.get(), std::memory_order_release);
    });
    return cache.get();
  }

  bool run(const Program& p, View s, Mode mode, size_t pos, Capture* out,
           const auto&... args) const {
    auto table = get(p, s.size() - pos, args...);
    return table && table->run(p, s, mode, pos, out, *table);
  }

  std::optional<size_t> count(const Program& p, View s,
                              const auto&... args) const {
    auto table = get(p, s.size(), args...);
    if (!table) return {};
    return table->count(p, s, *table);
  }
};

}  // namespace rexc::detail

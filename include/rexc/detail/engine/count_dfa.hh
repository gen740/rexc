#pragma once
#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>

#include "lazy_rows.hh"

namespace rexc::detail {

// Ordered, untagged DFA for non-nullable searches. Delay epsilon
// closure until the next symbol is available: assertions can then inspect
// both neighbors, including the distinct end-of-input column.
class CountDfa : private LazyRows {
  static constexpr int eof = 256, width = eof + 1;
  static constexpr Id beginning = 1, newline = 2, is_word = 4;
  std::atomic<bool> sampled{false};
  std::atomic_flag busy = ATOMIC_FLAG_INIT;
  Dfa rows;
  std::vector<Id> todo, key;
  std::vector<unsigned> seen;
  unsigned epoch = 0;
  Row initial[5]{};
  Row trial[5]{};

  // Compose a short block of transitions on demand when the set of
  // distinguishable bytes is small. Only the acceptance and stop
  // positions need to survive in addition to the destination row.
  struct Packed {
    static constexpr int accepted_at = 27, stopped_at = 24;
    static constexpr Row destination = (1u << stopped_at) - 1;
    static_assert(4096 * 512 < destination);
    std::uint16_t digits[4][256];
    std::vector<Row> edges, totals;
    bool replay = false;

    struct Prefix {
      std::uint64_t word;
      Row row = 0;
    } prefix[5]{};

    unsigned span = 0, columns = 1;

    // Convert only on a cold transition. A hot edge already carries
    // the destination scaled by the number of distinct input blocks.
    Row encode(Row raw) const {
      return (raw & ~destination) | ((raw & destination) / width * columns);
    }

    Row decode(Row state) const { return state / columns * width; }

    template <unsigned n>
    unsigned symbol(const unsigned char* bytes) const {
      unsigned key = 0;
      for (unsigned j = 0; j < n; ++j) key += digits[j][bytes[j]];
      return key;
    }

    bool reserve(std::vector<Row>& table, size_t states) const {
      // At most 2 MiB for each lazily populated table. On saturation
      // the ordinary one-byte transitions remain usable.
      if (table.size() >= states * columns) return true;
      if (states * columns > (1u << 19)) return false;
      table.resize(states * columns);
      return true;
    }

    explicit Packed(const Program& p) {
      // Always preserve every context distinction the next assertion
      // can observe. Word membership and LF need no separate columns
      // if this expression never tests the corresponding boundary.
      bool word_boundary = false, line_boundary = false;
      for (auto n : p.code) {
        word_boundary |= n.op == Op::boundary;
        line_boundary |= n.a && (n.op == Op::begin || n.op == Op::end);
      }
      unsigned char alphabet[256];
      auto n = partition_bytes(alphabet, p.sets, 256, word_boundary,
                               32 - line_boundary);
      if (!n) return;
      if (line_boundary) alphabet['\n'] = static_cast<unsigned char>(n++);
      // The actual radix keeps uneven alphabets compact. A row holds
      // at most 4096 composed transitions.
      span = n <= 8 ? 4 : n <= 16 ? 3 : 2;
      for (unsigned j = 0; j < span; ++j) {
        for (int c = 0; c < 256; ++c) digits[j][c] = alphabet[c] * columns;
        columns *= n;
      }
    }
  };

  std::unique_ptr<Packed> packed;
  bool long_seen = false;

  static Id context(int c) {
    return c == '\n' ? newline : word(c) ? is_word : 0;
  }

  template <class Accepts>
  [[gnu::noinline]] Row fill(const Program& p, Row state, int c,
                             Accepts accepts) {
    auto& active = *rows.states[(state & offset) / width];
    if (++epoch == 0) {
      std::fill(seen.begin(), seen.end(), 0);
      ++epoch;
    }
    Id flags = active.front();
    key.assign(1, context(c) | (flags & stop));
    todo.clear();
    if (!(flags & stop)) todo.push_back(p.entry);
    for (size_t i = active.size(); i > 1;) todo.push_back(active[--i]);
    while (!todo.empty()) {
      auto pc = todo.back();
      todo.pop_back();
      if (seen[pc] == epoch) continue;
      seen[pc] = epoch;
      auto n = p.code[pc];
      switch (n.op) {
        case Op::accept:
          key[0] |= hit | stop;
          todo.clear();
          continue;
        case Op::byte:
          if (c != eof && accepts(n.a, c)) key.push_back(n.b);
          continue;
        case Op::lazy:
        case Op::alt:
          todo.push_back(n.op == Op::alt ? n.b : n.a);
          todo.push_back(n.op == Op::alt ? n.a : n.b);
          continue;
        case Op::begin:
          if (!(flags & beginning) && !(n.a && (flags & newline))) continue;
          break;
        case Op::end:
          if (c != eof && !(n.a && c == '\n')) continue;
          break;
        case Op::boundary:
          if (bool(flags & is_word) == word(c)) continue;
          break;
        case Op::save:
          break;
        default:
          return 0;
      }
      todo.push_back(n.b);
    }
    // An unlocked empty frontier restarts at the next byte.
    if (key.size() == 1 && !(key[0] & stop)) key.push_back(p.entry);
    if (rows.states.size() >= 512) return 0;
    auto next = rows.intern(key, width);
    rows.edges[(state & offset) + c] = next;
    return next;
  }

  template <class Accepts>
  [[gnu::noinline]] Row compose(const Program& p, Row state,
                                const unsigned char* bytes, unsigned span,
                                Accepts accepts) {
    Row flags = 0;
    for (unsigned j = 0; j < span; ++j) {
      auto c = bytes[j];
      Row next = rows.edges[state + c];
      if (!next) next = fill(p, state, c, accepts);
      if (!next) return 0;
      if (next & accept) flags = accept | (j << Packed::accepted_at);
      if (next & terminal) return terminal | flags | (j << Packed::stopped_at);
      state = next & offset;
    }
    return state | flags;
  }

  template <unsigned span, bool existence, class Accepts>
  [[gnu::always_inline]] bool blocks(const Program& p, View text,
                                     Accepts accepts, Packed& cache, Row& state,
                                     size_t& i, size_t& end) {
    if (!cache.reserve(cache.edges, rows.states.size())) return false;
    auto row = cache.encode(state);
    auto bytes = reinterpret_cast<const unsigned char*>(text.data());
    for (; text.size() - i >= span; i += span) {
      unsigned symbol = cache.symbol<span>(bytes + i);
      // reserve() covers every scaled destination. Put the independent
      // symbol addition before the row-dependent load on AArch64.
      Row next = (cache.edges.data() + symbol)[row];
      if (next - 1 >= accept - 1) {
        if (!next) {
          next = cache.encode(
              compose(p, cache.decode(row), bytes + i, span, accepts));
          if (!next) {
            state = 0;
            return false;
          }
          if (!cache.reserve(cache.edges, rows.states.size())) {
            state = cache.decode(row);
            return false;
          }
          cache.edges[row + symbol] = next;
        }
        if (next & accept) {
          end = i + ((next >> Packed::accepted_at) & 3);
          if constexpr (existence) return true;
        }
        if (next & terminal) {
          i += (next >> Packed::stopped_at) & 3;
          return true;
        }
        next &= Packed::destination;
      }
      row = next;
    }
    state = cache.decode(row);
    return false;
  }

  Row entry(const Program& p, Id left, bool sparse) {
    Row& first = sparse ? trial[left] : initial[left];
    if (!first) {
      key = {Id(left | (sparse ? stop : 0)), Id(p.entry)};
      first = rows.intern(key, width);
    }
    return first;
  }

  // The previous edge may have accepted just before consuming one
  // speculative byte. Reconstruct that byte only when every incoming
  // byte instruction agrees on its equivalence class. Without assertions
  // the new search has no need for the context before that byte. This
  // also works at the seam between two cached blocks.
  int previous_symbol(const Program& p, Row state) const {
    const auto& active = *rows.states[state / width];
    if (p.min_bytes < 2 || p.code.size() > limit || active.size() < 2 ||
        !(active.front() & hit))
      return -1;
    int previous = -1;
    for (auto n : p.code) {
      if (n.op == Op::begin || n.op == Op::end || n.op == Op::boundary)
        return -1;
      if (n.op != Op::byte || n.b != active[1]) continue;
      for (unsigned k = 0; k < 4; ++k)
        for (auto bits = p.sets[n.a].words[k]; bits; bits &= bits - 1) {
          int c = 64 * k + std::countr_zero(bits);
          if (previous >= 0 &&
              packed->digits[0][previous] != packed->digits[0][c])
            return -1;
          previous = c;
        }
    }
    return previous;
  }

  // A dense scan only needs the number of non-overlapping matches.
  // Fuse terminal acceptance and restart, replaying at most one known
  // byte. A longer or ambiguous replay falls back to the ordered engine.
  // Never commit a partial total.
  template <class Accepts>
  [[gnu::noinline]] Row accumulate(const Program& p, Row state,
                                   const unsigned char* bytes, unsigned span,
                                   Accepts accepts) {
    Row count = 0;
    for (unsigned j = 0; j < span; ++j) {
      int c = bytes[j];
      Row next = rows.edges[state + c];
      if (!next) next = fill(p, state, c, accepts);
      if (!next) return 0;
      if (next & terminal) {
        if (next & accept) {
          auto left = rows.states[state / width]->front() &
                      (beginning | is_word | newline);
          state = entry(p, left, false);
        } else {
          auto previous = previous_symbol(p, state);
          if (previous < 0) return 0;
          state = entry(p, 0, false);
          if (!state) return 0;
          auto replay = rows.edges[state + previous];
          if (!replay) replay = fill(p, state, previous, accepts);
          if (replay & (terminal | accept)) return 0;
          state = replay;
        }
        if (!state) return 0;
        next = rows.edges[state + c];
        if (!next) next = fill(p, state, c, accepts);
        if (!next || next & (terminal | accept)) return 0;
        ++count;
      }
      state = next & offset;
    }
    return state | (count << Packed::stopped_at);
  }

  template <unsigned span, class Accepts>
  std::optional<size_t> dense(const Program& p, View text, Accepts accepts,
                              Packed& cache, size_t start) {
    auto bytes = reinterpret_cast<const unsigned char*>(text.data());
    Row state = entry(p, start ? context(bytes[start - 1]) : beginning, false);
    if (!state) return {};
    auto& table = cache.totals;
    if (!cache.reserve(table, rows.states.size())) return {};
    auto row = cache.encode(state);
    size_t total = 0, i = start;
    for (; text.size() - i >= span; i += span) {
      unsigned symbol = cache.symbol<span>(bytes + i);
      // Match the load order in blocks(). Only the final index
      // depends on the previous transition.
      auto next = (table.data() + symbol)[row];
      if (!next) {
        next = cache.encode(
            accumulate(p, cache.decode(row), bytes + i, span, accepts));
        if (!next) return {};
        if (!cache.reserve(table, rows.states.size())) return {};
        table[row + symbol] = next;
      }
      total += next >> Packed::stopped_at;
      row = next & Packed::destination;
    }
    state = cache.decode(row);
    if (i < text.size()) {
      auto next = accumulate(p, state, bytes + i, text.size() - i, accepts);
      if (!next) return {};
      total += next >> Packed::stopped_at;
      state = next & Packed::destination;
    }
    Row end = rows.edges[state + eof];
    if (!end) end = fill(p, state, eof, accepts);
    if (!end) return {};
    if ((end & terminal) && !(end & accept)) {
      // Only one byte remains after the previous acceptance.
      if (p.min_bytes >= 2 && (rows.states[state / width]->front() & hit))
        return total + 1;
      return {};
    }
    return total + bool(end & accept);
  }

 public:
  enum class Query { short_count, count, contains };

  // The three byte queries share one instantiation of the row builder.
  static auto byte_sets(const Program& p) {
    return [&p](int id, int c) { return p.sets[id].has(c); };
  }

  // The first traversal stays on the ordinary matcher. Cache construction
  // is useful only when the compiled expression is reused.
  bool reused() {
    if (sampled.load(std::memory_order_relaxed)) return true;
    sampled.store(true, std::memory_order_relaxed);
    return false;
  }

  // Assertion-free programs with an unconditional one-symbol fallback.
  // Decode class IDs on demand. A transition accepts the offset *before*
  // its lookahead symbol, so a lower-priority endpoint may require replay.
  template <class Accepts, class Decode, class Skip>
  std::optional<size_t> count_symbols(const Program& p, size_t size,
                                      Accepts accepts, Decode decode,
                                      Skip skip) {
    if (busy.test_and_set(std::memory_order_acquire)) return {};
    Lease lease{busy};
    Row first = 0;
    size_t total = 0, budget = size;
    for (size_t pos = 0; pos < size;) {
      if (skip(pos, total)) continue;
      if (!first) {
        if (seen.empty()) seen.resize(p.code.size());
        first = entry(p, beginning, true);
        if (!first) return {};
      }
      Row state = first;
      size_t end = pos, i = pos;
      for (;;) {
        auto at = i;
        int c = at == size ? eof : decode(i);
        if (c < 0) return {};
        Row next = rows.edges[state + c];
        if (!next) next = fill(p, state, c, accepts);
        if (!next) return {};
        if (next & accept) end = at;
        if ((next & terminal) || c == eof) break;
        state = next & offset;
      }
      if (end == pos || i - end > budget) return {};
      budget -= i - end;
      ++total;
      pos = end;
    }
    return total;
  }

  template <class Accepts>
  std::optional<size_t> count(const Program& p, View text, Accepts accepts) {
    return count<Query::short_count>(
        p, text, accepts, 0, [](size_t i) { return i; }, false);
  }

  template <Query Q, class Accepts, class Seek>
  std::optional<size_t> count(const Program& p, View text, Accepts accepts,
                              size_t pos, Seek seek, bool sparse) {
    if (!p.min_bytes || pos > text.size() ||
        (Q == Query::short_count && text.size() > 256) ||
        busy.test_and_set(std::memory_order_acquire))
      return {};
    Lease lease{busy};
    if (seen.empty()) seen.resize(p.code.size());
    [[maybe_unused]] Packed* cache = nullptr;
    if constexpr (Q != Query::short_count) {
      if (text.size() - pos >= 1024) {
        if (!packed && long_seen) packed = std::make_unique<Packed>(p);
        long_seen = true;
        if (packed && packed->span) cache = packed.get();
      }
    }
    auto fused = [&](size_t start) -> std::optional<size_t> {
      std::optional<size_t> n;
      if constexpr (Q == Query::count) {
        if (cache && !cache->replay) {
          switch (cache->span) {
            case 4:
              n = dense<4>(p, text, accepts, *cache, start);
              break;
            case 3:
              n = dense<3>(p, text, accepts, *cache, start);
              break;
            case 2:
              n = dense<2>(p, text, accepts, *cache, start);
              break;
          }
          if (!n) cache->replay = true;
        }
      }
      return n;
    };
    if (!sparse)
      if (auto n = fused(pos)) return n;
    [[maybe_unused]] size_t origin = pos, covered = 0;
    size_t total = 0;
    [[maybe_unused]] size_t budget = text.size() - pos;
    while (text.size() - pos >= p.min_bytes) {
      if constexpr (Q != Query::short_count) {
        if (sparse) {
          pos = seek(pos);
          if (pos > text.size() || text.size() - pos < p.min_bytes) break;
        }
      }
      Id left =
          pos ? context(static_cast<unsigned char>(text[pos - 1])) : beginning;
      // A sparse filter can supply the next start. Lock the frontier
      // to this start only and return to the filter on a failed probe.
      Row state = entry(p, left, sparse);
      if (!state) return {};
      size_t end = pos;
      size_t i = pos;
      bool finished = false;
      if constexpr (Q != Query::short_count) {
        if (cache) {
          // Repeated record headers can contribute the same first
          // eight transitions from each input context. Reuse only
          // exact words with no intervening acceptance or stop.
          if (sparse && text.size() - i >= 8) {
            auto& prefix = cache->prefix[left];
            std::uint64_t word;
            std::memcpy(&word, text.data() + i, sizeof(word));
            if (!prefix.row) {
              prefix.word = word;
              auto edge = compose(
                  p, state,
                  reinterpret_cast<const unsigned char*>(text.data() + i), 8,
                  accepts);
              prefix.row =
                  !edge || (edge & (accept | terminal)) ? terminal : edge;
            }
            if (prefix.row != terminal && prefix.word == word) {
              i += sizeof(word);
              state = prefix.row;
            }
          }
          constexpr bool existence = Q == Query::contains;
          switch (cache->span) {
            case 4:
              finished =
                  blocks<4, existence>(p, text, accepts, *cache, state, i, end);
              break;
            case 3:
              finished =
                  blocks<3, existence>(p, text, accepts, *cache, state, i, end);
              break;
            case 2:
              finished =
                  blocks<2, existence>(p, text, accepts, *cache, state, i, end);
              break;
            default:
              break;
          }
          if (!state) return {};
          if constexpr (existence)
            if (end != pos) return 1;
        }
      }
      if (!finished) {
#if defined(REXC_DETAIL_NEON)
        // Unroll hot transitions, resuming at the first cold or accepting edge.
        for (; text.size() - i >= 4;) {
          auto step = [&]() {
            Row next = rows.edges[state + static_cast<unsigned char>(text[i])];
            if (next - 1 >= accept - 1) return false;
            state = next;
            ++i;
            return true;
          };
          if (!step() || !step() || !step() || !step()) break;
        }
#endif
        for (; i <= text.size(); ++i) {
          int c = i == text.size() ? eof : static_cast<unsigned char>(text[i]);
          Row next = rows.edges[state + c];
          // One unsigned comparison handles zero (cold transition) and
          // both flag bits. Ordinary edges are positive row offsets.
          if (next - 1 >= accept - 1) {
            if (!next) next = fill(p, state, c, accepts);
            if (!next) return {};
            if (next & accept) {
              if constexpr (Q == Query::contains) return 1;
              end = i;
            }
            if (next & terminal) break;
            next &= offset;
          }
          state = next;
        }
      }
      if (end == pos) {
        if constexpr (Q != Query::short_count) {
          if (sparse) {
            if (i - pos >= budget)
              sparse = false;
            else
              budget -= i - pos;
            ++pos;
            continue;
          }
        }
        break;
      }
      if constexpr (Q == Query::count) {
        // A preferred branch may inspect a suffix before yielding to
        // a shorter alternative. Charge every replayed byte against
        // one budget for the entire subject. Discard partial counts
        // on exhaustion, just as on cache saturation.
        if (i - end > budget) return {};
        budget -= i - end;
      }
      ++total;
      if constexpr (Q == Query::count) {
        // Sample eight matches. If there is one per 40 bytes or the
        // spans cover most of the input so far, fuse the remaining
        // restarts into the DFA. Only switch at a match boundary.
        covered += end - pos;
        if (sparse && total == 8 &&
            (end - origin <= 320 || covered > (end - origin) / 2))
          if (auto n = fused(end)) return total + *n;
      }
      pos = end;
    }
    return total;
  }
};

}  // namespace rexc::detail

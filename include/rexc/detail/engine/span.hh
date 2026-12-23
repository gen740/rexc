#pragma once
#include "../base/util.hh"
#include "run.hh"

namespace rexc::detail {

// A full-match tagged DFA whose outputs need no live registers. A boundary
// is either a fixed distance from the start, a fixed distance from the end,
// or absent. Some expressions need a different recipe per accepting row.
struct SpanPlan {
  static constexpr size_t rows = 16, slots = inline_tags - 2, threads = 8;
  static constexpr int missing = 127;

  // Nonnegative values count from the start. Negative values encode
  // the complement of a distance from the end, so both zeros are distinct.
  struct Recipe {
    signed char tags[slots]{};

    constexpr void apply(View s, size_t groups, Capture* out) const {
      auto resolve = [&](int v) {
        return v < 0 ? s.size() - size_t(~v) : size_t(v);
      };
      out[0] = s;
      for (size_t i = 1; i < groups; ++i) {
        auto tag = tags + 2 * (i - 1);
        if (tag[0] == missing) continue;
        auto first = resolve(tag[0]);
        out[i] = s.substr(first, resolve(tag[1]) - first);
      }
    }
  };

  // A deterministic path can enter a greedy literal cycle after a
  // fixed prefix. Prove that taking every complete copy leaves exactly
  // one possible exit. Saves on that cycle belong to the last copy.
  struct Cycle {
    Recipe tags;
    char bytes[96]{};
    size_t head = 0, period = 0, total = 0;

    constexpr bool match(View s) const {
      if (s.size() < total || (s.size() - total) % period) return false;
      auto width = total - head - period;
      auto tail = s.size() - width;
      return s.starts_with(View(bytes, head + period)) &&
             s.ends_with(View(bytes + head + period, width)) &&
             s.substr(head, tail - head - period) ==
                 s.substr(head + period, tail - head - period);
    }
  };

  // The callback returns one complete encoding (most significant byte
  // first), or ~0u for a predicate with more than one possible scalar.
  static constexpr base::Option<Cycle> cycle(const auto& p, auto encoded) {
    using enum Op;
    if (p.names.size() < 2 || p.names.size() > inline_slots || p.code.empty() ||
        p.code.size() > 64)
      return {};
    Cycle result;
    base::fill_n(result.tags.tags, slots, missing);
    unsigned from_end = 0;
    int pc = p.entry;
    if (p.code[pc].op == begin) pc = p.code[pc].b;
    unsigned guard = ~0u;
    size_t fuel = 2 * p.code.size();
    auto step = [&](bool prefix) {
      if (!fuel--) return false;
      auto n = p.code[pc];
      pc = n.b;
      if (n.op == save) {
        if (!valid_tag(n.a, p.names.size())) return false;
        result.tags.tags[n.a - 2] = result.total;
        if (!prefix) from_end |= 1u << (n.a - 2);
        return true;
      }
      if (n.op != byte) return false;
      unsigned value = encoded(n.a);
      if (value == ~0u) return false;
      if (!prefix && result.total == result.head) guard = value;
      if (result.period && result.total == result.head + result.period &&
          value == guard)
        return false;
      for (int j = (base::bit_width(value | 1u) - 1) / 8; j >= 0; --j) {
        if (result.total == sizeof(result.bytes)) return false;
        result.bytes[result.total++] = char(value >> (8 * j));
      }
      return true;
    };
    while (p.code[pc].op != alt)
      if (!step(true)) return {};
    result.head = result.total;
    int split = pc;
    pc = p.code[split].a;
    while (pc != split)
      if (!step(false)) return {};
    result.period = result.total - result.head;
    if (!result.period) return {};
    pc = p.code[split].b;
    while (pc) {
      auto n = p.code[pc];
      if (n.op == end && !n.b) break;
      if (n.op == alt) {
        // An outer loop can also try to start a fresh iteration.
        // Its preferred arm must require the same first scalar.
        if (result.total != result.head + result.period || !fuel--) return {};
        auto next = p.code[n.a];
        while (next.op == save) {
          if (!fuel--) return {};
          next = p.code[next.b];
        }
        if (next.op != byte || encoded(next.a) != guard) return {};
        pc = n.b;
      } else if (!step(false))
        return {};
    }
    for (unsigned i = 0; i < slots; ++i) {
      auto& tag = result.tags.tags[i];
      if (from_end & (1u << i)) tag = ~(int(result.total) - tag);
      if ((i & 1) && (tag == missing) != (result.tags.tags[i - 1] == missing))
        return {};
    }
    return result;
  }

  // When both ends are anchored and every consuming edge accepts every
  // byte, a single unbounded class loop absorbs exactly the excess over
  // the fixed width. Resolve tags on either side without reading the input.
  static constexpr base::Option<Recipe> universal(const auto& p) {
    if (p.names.size() <= 1 || p.names.size() > inline_slots || p.straight ||
        p.min_bytes >= missing)
      return {};
    bool begin = false, end = false, loop = false;
    int width = 0;
    Recipe result;
    base::fill_n(result.tags, slots, missing);
    auto any = [&](int id) {
      for (auto w : p.sets[id].words)
        if (~w) return false;
      return true;
    };
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      switch (n.op) {
        case Op::save:
          result.tags[n.a - 2] = loop ? ~(int(p.min_bytes) - width) : width;
          break;
        case Op::begin:
          if (n.a || loop || width || end) return {};
          begin = true;
          break;
        case Op::end:
          if (n.a || !loop || width != int(p.min_bytes)) return {};
          end = true;
          break;
        case Op::byte:
          if (end || !any(n.a)) return {};
          ++width;
          break;
        case Op::alt:
        case Op::lazy: {
          auto child = p.code[n.a];
          if (loop || child.op != Op::byte || child.b != pc || !any(child.a))
            return {};
          loop = true;
          break;
        }
        default:
          return {};
      }
    }
    if (begin && end) return result;
    return {};
  }

  Recipe result[rows + 1]{};

  enum Kind { fallback, common, per_state, before_last } kind = fallback;

  // Keep both coordinates while possible. A join may forget a coordinate,
  // never invent one. An unknown intermediate tag can still be overwritten.
  static constexpr int unknown = 126;

  struct Position {
    unsigned char front = missing, back = missing;

    constexpr void merge(Position other) {
      if (front != other.front) front = unknown;
      if (back != other.back) back = unknown;
    }

    constexpr bool operator==(const Position&) const = default;
  };

  struct Tags {
    Position value[slots];

    constexpr void merge(const Tags& other, size_t count) {
      for (size_t i = 0; i < count; ++i) value[i].merge(other.value[i]);
    }

    constexpr bool emit(Recipe& r, size_t count) const {
      for (size_t i = 0; i < count; ++i) {
        auto v = value[i];
        if (v.front == unknown && v.back >= unknown) return false;
        r.tags[i] = v.front == unknown ? ~int(v.back) : int(v.front);
        if ((i & 1) && (r.tags[i] == missing) != (r.tags[i - 1] == missing))
          return false;
      }
      return true;
    }
  };

  struct Thread {
    int pc = 0;
    Tags tags;
  };

  struct State {
    Thread pending[threads];
    size_t count = 0;
    unsigned char depth = 0;
    bool dirty = false;

    // The Boolean DFA stores an unordered subset. Require the same priority
    // order on every incoming edge before using a row as a tagged state.
    constexpr bool join(const State& src, size_t slots_used) {
      if (!count) {
        *this = src;
        dirty = true;
        return true;
      }
      if (count != src.count) return false;
      if (depth != src.depth && depth != unknown) {
        depth = unknown;
        dirty = true;
      }
      for (size_t i = 0; i < count; ++i) {
        if (pending[i].pc != src.pending[i].pc) return false;
        for (size_t j = 0; j < slots_used; ++j) {
          auto& tag = pending[i].tags.value[j];
          auto old = tag;
          tag.merge(src.pending[i].tags.value[j]);
          if (tag != old) dirty = true;
        }
      }
      return true;
    }
  };

  // Traverse saves and splits in exactly Runner::visit order. The first
  // thread at a PC wins, including through nullable cycles. Accept is only
  // relevant at EOF; a byte transition must keep lower-priority threads.
  struct Closure {
    Bits seen;
    Thread bytes[threads];
    size_t count = 0;
    bool accepted = false;
    Tags final;

    constexpr bool visit(const auto& p, int pc, Tags& tags, unsigned char pos) {
      if (seen.has(pc)) return true;
      seen.set(pc);
      auto n = p.code[pc];
      switch (n.op) {
        case Op::accept:
          accepted = true;
          final = tags;
          return true;
        case Op::begin:
          return pos != 0 || visit(p, n.b, tags, pos);
        case Op::end:
          // Only a terminal end assertion contributes no consuming paths.
          return n.b == 0 && visit(p, 0, tags, pos);
        case Op::save: {
          if (!valid_tag(n.a, p.names.size())) return false;
          auto& tag = tags.value[n.a - 2];
          auto old = tag;
          tag = {pos, 0};
          bool ok = visit(p, n.b, tags, pos);
          tag = old;
          return ok;
        }
        case Op::alt:
          return visit(p, n.a, tags, pos) && visit(p, n.b, tags, pos);
        case Op::lazy:
          return visit(p, n.b, tags, pos) && visit(p, n.a, tags, pos);
        case Op::byte:
          if (count == threads) return false;
          bytes[count++] = {pc, tags};
          return true;
        default:
          return false;
      }
    }
  };

  constexpr SpanPlan() = default;

  constexpr explicit SpanPlan(const auto& p) {
    if (p.names.size() < 2 || p.names.size() > inline_slots || p.straight ||
        p.rows.empty() || p.rows.size() > rows || p.width > 16 ||
        p.code.size() > 64)
      return;
    size_t used = 2 * (p.names.size() - 1);
    unsigned char reps[16]{};
    for (int c = 255; c >= 0; --c) reps[p.classes[c]] = c;
    State state[rows]{};
    state[0].pending[0].pc = p.entry;
    state[0].count = 1;
    state[0].dirty = true;
    Tags outputs[rows]{};
    // If the final byte merges different accepting paths, retain its
    // source row as a second possible key for the output recipe.
    Tags incoming[rows]{};
    bool incoming_rows[rows]{};
    // Bound work even for patterns with many re-joins. Abandon the plan
    // if the facts have not converged within the compilation budget.
    unsigned budget = 192;
    bool changed;
    do {
      changed = false;
      for (size_t i = 0; i < p.rows.size(); ++i) {
        if (!state[i].dirty) continue;
        if (budget < unsigned(p.width)) return;
        budget -= p.width;
        changed = true;
        state[i].dirty = false;
        auto src = state[i];
        Closure active{};
        for (size_t j = 0; j < src.count; ++j) {
          auto& thread = src.pending[j];
          if (!active.visit(p, thread.pc, thread.tags, src.depth)) return;
        }
        if (active.accepted != p.rows[i].accept) return;
        if (active.accepted) outputs[i] = active.final;
        incoming_rows[i] = false;
        for (int c = 0; c < p.width; ++c) {
          State dst{};
          dst.depth = src.depth < unknown ? src.depth + 1 : unknown;
          Bits seen;
          for (size_t j = 0; j < active.count; ++j) {
            auto& thread = active.bytes[j];
            auto n = p.code[thread.pc];
            if (!p.sets[n.a].has(reps[c]) || seen.has(n.b)) continue;
            seen.set(n.b);
            auto& next = dst.pending[dst.count++];
            next = {n.b, thread.tags};
            for (size_t k = 0; k < used; ++k) {
              auto& back = next.tags.value[k].back;
              if (back < unknown) ++back;
            }
          }
          if (!dst.count) continue;
          auto to = p.edges[i * p.width + c];
          if (!state[to].join(dst, used)) return;
          if (p.rows[to].accept) {
            Closure end{};
            for (size_t j = 0; j < dst.count && !end.accepted; ++j) {
              auto& t = dst.pending[j];
              if (!end.visit(p, t.pc, t.tags, dst.depth)) return;
            }
            if (!end.accepted) return;
            if (incoming_rows[i])
              incoming[i].merge(end.final, used);
            else
              incoming[i] = end.final;
            incoming_rows[i] = true;
          }
        }
      }
    } while (changed);
    Tags shared;
    bool first = true, by_row = true;
    for (size_t i = 0; i < p.rows.size(); ++i) {
      if (!p.rows[i].accept) continue;
      if (!state[i].count) return;
      if (!outputs[i].emit(result[i], used)) by_row = false;
      if (first)
        shared = outputs[i];
      else
        shared.merge(outputs[i], used);
      first = false;
    }
    if (first) return;
    Recipe recipe;
    if (shared.emit(recipe, used)) {
      result[0] = recipe;
      kind = common;
    } else if (by_row) {
      kind = per_state;
    } else {
      if (p.rows[0].accept && !outputs[0].emit(result[rows], used)) return;
      for (size_t i = 0; i < p.rows.size(); ++i)
        if (incoming_rows[i] && !incoming[i].emit(result[i], used)) return;
      kind = before_last;
    }
  }

  constexpr void match(const auto& p, View s, Capture* out, int required,
                       auto verify) const {
    if (reject_suffix(p, s, required)) return;
    size_t row = 0;
    if (kind == common) {
      if (!verify()) return;
    } else if (kind == before_last && !s.empty()) {
      row = test_state(p, s.substr(0, s.size() - 1));
      auto c = p.classes[static_cast<unsigned char>(s.back())];
      if (!p.rows[p.edges[row * p.width + c]].accept) return;
    } else {
      row = test_state(p, s);
      if (!p.rows[row].accept) return;
      if (kind == before_last) row = rows;
    }
    result[row].apply(s, p.names.size(), out);
  }
};

}  // namespace rexc::detail

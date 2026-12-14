#pragma once
#include <string>

#include "delimited.hh"
#include "jit.hh"
#include "run.hh"
#include "suffix.hh"
#include "window.hh"

namespace rexc::detail {

struct Shape {
  size_t names, sets, code, rows, edges;
};

template <auto P>
consteval Shape shape() {
  auto p = Compiler{P.view()}.build();
  return {p.names.size(), p.sets.size(), p.code.size(), p.rows.size(),
          p.edges.size()};
}

template <Shape S>
struct Frozen {
  std::array<Name, S.names> names;
  std::array<Bits, S.sets> sets;
  std::array<Node, S.code> code;
  std::array<Row, S.rows> rows;
  std::array<std::uint16_t, S.edges> edges;
  std::array<unsigned char, 256> classes;
  int entry, width;
  bool straight;
  size_t length;
  int run_set;
  size_t minimum;

  consteval Frozen(Program p)
      : classes(p.classes),
        entry(p.entry),
        width(p.width),
        straight(p.straight),
        length(p.length),
        run_set(p.run_set),
        minimum(p.minimum) {
    std::copy(p.names.begin(), p.names.end(), names.begin());
    std::copy(p.sets.begin(), p.sets.end(), sets.begin());
    std::copy(p.code.begin(), p.code.end(), code.begin());
    std::copy(p.rows.begin(), p.rows.end(), rows.begin());
    std::copy(p.edges.begin(), p.edges.end(), edges.begin());
  }
};

template <auto P>
inline constexpr Frozen<shape<P>()> program{Compiler{P.view()}.build()};

// Specialize small fixed-width patterns into independent byte tests.
// Positions of captures (including the last iteration of a repeated
// group) can be resolved at compile time.
template <auto P>
struct Fixed {
  static constexpr auto& p = program<P>;
  static constexpr auto sets = [] {
    std::array<int, p.length> result{};
    size_t pos = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte) result[pos++] = n.a;
    }
    return result;
  }();
  std::array<size_t, 2 * p.names.size()> offsets{};
  bool begin = false, end = false, possible = true;

  consteval Fixed() {
    offsets.fill(View::npos);
    size_t pos = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte) ++pos;
      if (n.op == Op::save) offsets[n.a] = pos;
      if (n.op == Op::begin) {
        begin = true;
        possible &= pos == 0;
      }
      if (n.op == Op::end) {
        end = true;
        possible &= pos == p.length;
      }
    }
  }

  template <size_t I>
  constexpr bool check(unsigned char c) const {
    constexpr int id = sets[I];
    constexpr Interval range(p.sets[id]);
    if constexpr (range.hi >= 0)
      return unsigned(c - range.lo) <= unsigned(range.hi - range.lo);
    else
      return p.sets[id].has(c);
  }

  template <size_t... I>
  constexpr bool accepts(View s, size_t start, std::index_sequence<I...>) const {
    return (check<I>(static_cast<unsigned char>(s[start + I])) && ...);
  }

  // Full matches never need a candidate filter. Keep this path small
  // enough to inline into callers even when the search plan grows.
  constexpr bool full(View s) const {
    return possible && s.size() == p.length &&
           accepts(s, 0, std::make_index_sequence<p.length>{});
  }

  constexpr size_t locate(View s, Mode mode, size_t start) const {
    if (!possible || s.size() < p.length ||
        (mode == Mode::full && s.size() != p.length))
      return View::npos;
    auto last = mode == Mode::search && !begin ? s.size() - p.length : 0;
    if (end) start = std::max(start, s.size() - p.length);
    constexpr auto filter = fixed_filter(p);
    for (; start <= last; ++start) {
      if (mode == Mode::search && !begin && !end) {
#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(REXC_DISABLE_SIMD)
        // Fixed constraints bypass dynamic filter dispatch.
        if constexpr (filter.gap >= 3 && !filter.fold) {
          if (!std::is_constant_evaluated()) {
            auto hit =
                scan_pair<false>(s, start + filter.offset, last + filter.offset,
                                 filter.byte, filter.second, filter.gap);
            if (hit == View::npos) return hit;
            start = hit - filter.offset;
          } else
            start = filter.next(s, start, last);
        } else
#endif
          start = filter.next(s, start, last);
        if (start == View::npos) return start;
      }
      if (accepts(s, start, std::make_index_sequence<p.length>{})) return start;
    }
    return View::npos;
  }

  [[gnu::always_inline]] constexpr void capture(View s, size_t pos,
                                                Capture* out) const {
    if (pos == View::npos) return;
    out[0] = s.substr(pos, p.length);
    for (size_t i = 2; i < offsets.size(); i += 2)
      if (offsets[i] != View::npos)
        out[i / 2] = s.substr(pos + offsets[i], offsets[i + 1] - offsets[i]);
  }
};

template <auto P>
inline constexpr Fixed<P> fixed{};

// The static run matcher can index the entire byte alphabet directly.
// This avoids a variable word selection and shift on every input byte.
template <auto P>
struct RunTable {
  bool member[256]{};

  consteval RunTable() {
    constexpr auto& p = program<P>;
    for (int c = 0; c < 256; ++c) member[c] = p.sets[p.run_set].has(c);
  }

  constexpr bool has(unsigned char c) const { return member[c]; }
};

template <auto P>
inline constexpr RunTable<P> run_table{};

struct Compiled {
  std::string group_names;
  Program program;
  Native native;
  Direct direct;
  Filter filter;
  // Zero disables this guard. Only anchored plans with proven width
  // can reject a subject before the search machinery runs.
  size_t anchored_width = 0;
  int initial = -1;

  bool rejects(View text, size_t start) const {
    return anchored_width && (start || text.size() < anchored_width ||
                              (initial >= 0 && text.front() != char(initial)));
  }
  // Non-empty capture-free literals and standalone byte classes can
  // advance an iterator by replacing only its whole-match span.
  enum class Simple { none, literal, triple, byte_class, run, choices };
  Simple simple = Simple::none;
  char literal[64]{};

  Capture scan_simple(View s, size_t start) const {
    if (start >= s.size()) return {};
    if (simple == Simple::choices) {
      auto hit = alternatives.search(s, start);
      if (hit.empty()) return {};
      return hit;
    }
    if (simple == Simple::run) {
      Capture result;
      scan_run(program, s, Mode::search, start, &result);
      return result;
    }
    if (simple == Simple::byte_class) {
      auto pos = run.locate(program, s, start);
      if (pos != View::npos) return s.substr(pos, 1);
      return {};
    }
    auto n = direct.length;
    if (n == 1) {
      auto pos = s.find(literal[0], start);
      if (pos != View::npos) return s.substr(pos, 1);
      return {};
    }
    if (n > s.size() - start) return {};
    auto last = s.size() - n;
    View needle(literal, n);
    for (; start <= last; ++start) {
      start = filter.next(s, start, last);
      if (start == View::npos) break;
      auto candidate = s.substr(start, n);
      if (candidate == needle) return candidate;
    }
    return {};
  }

  Alternatives alternatives;
  ClassRun run;
  Window window;
  Delimited delimited;
  Sequence sequence;
  Suffix suffix;
  std::array<size_t, 18> offsets{};

  // Only names survive compilation. Short names fit in the string's
  // inline storage even when the source pattern is much longer.
  void save_names(View s) {
    for (size_t i = 1; i < program.names.size(); ++i) {
      auto& name = program.names.entries[i];
      auto offset = group_names.size();
      group_names.append(s.substr(name.offset, name.length));
      name.offset = offset;
    }
  }

  explicit Compiled(View s, bool native_enabled) {
    Compiler cursor{s};
    if (direct.parse(cursor, filter, offsets)) {
      program.names = cursor.p.names;
      program.length = direct.length;
      if (direct.begin && direct.length) {
        anchored_width = direct.length;
        if (!filter.offset) initial = filter.byte;
      }
      if (direct.length && !direct.begin && !direct.end && !direct.run &&
          program.names.size() == 1) {
        simple = Simple::literal;
        for (size_t i = 0; i < direct.length; ++i) {
          auto r = direct.ranges[i];
          if (r.lo != r.hi) {
            simple = Simple::none;
            break;
          }
          literal[i] = char(r.lo);
        }
        if (simple == Simple::literal) {
          filter.prefer_rare(View(literal, direct.length));
          // Capitals and punctuation often have sparse initial matches.
          if (direct.length == 3 && literal[0] >= 'a' && literal[0] <= 'z')
            simple = Simple::triple;
        }
      }
      save_names(s);
      if (native_enabled) native.build(program, direct);
      return;
    }
    filter = {};
    program = Compiler{s}.build();
    save_names(s);
    alternatives = Alternatives(program);
    if (alternatives.count) simple = Simple::choices;
    run = ClassRun(program);
    if (run.head < 0 && run.tail >= 0 && program.straight &&
        program.names.size() == 1)
      simple = Simple::byte_class;
    if (program.run_set >= 0 && program.minimum) simple = Simple::run;
    if (!program.straight) {
      sequence = Sequence(program);
      if (!sequence.valid) {
        suffix = Suffix(program);
        if (!suffix.length) {
          window = Window(program);
          if (window.anchored && window.length) {
            anchored_width = window.length;
            if (!window.filter.offset) initial = window.filter.byte;
          }
          delimited = Delimited(program);
        }
      }
    }
    if (program.straight) {
      filter = fixed_filter(program);
      if (program.names.size() <= offsets.size() / 2) {
        offsets.fill(View::npos);
        size_t pos = 0;
        for (int pc = program.entry; pc; pc = program.code[pc].b) {
          auto n = program.code[pc];
          if (n.op == Op::byte) ++pos;
          if (n.op == Op::save) offsets[n.a] = pos;
        }
      }
    }
    if (native_enabled) native.build(program, direct);
  }
};

}  // namespace rexc::detail

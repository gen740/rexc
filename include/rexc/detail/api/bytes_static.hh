#pragma once
#include "../base/view.hh"
#include "../engine/chain.hh"
#include "../engine/span.hh"
#include "../engine/static_loop.hh"
#include "../engine/static_paths.hh"
#include "../engine/static_search.hh"
#include "../scan/scan_alternatives.hh"
#include "../scan/scan_cursor.hh"
#include "../scan/window.hh"
#include "range.hh"
#include "static_match.hh"

namespace rexc::bytes {

template <Literal P>
struct StaticRegex;

}  // namespace rexc::bytes

namespace rexc::detail {

template <Literal P>
struct RangeCursor<bytes::StaticRegex<P>> : LiteralCursor {};

}  // namespace rexc::detail

namespace rexc::bytes {

template <Literal P>
using StaticMatch = detail::StaticMatch<P, detail::program<P>, StaticRegex<P>>;

template <Literal P>
struct StaticRegex : public detail::BufferInput<StaticRegex<P>> {
  using detail::BufferInput<StaticRegex>::match;
  using detail::BufferInput<StaticRegex>::prefix;
  using detail::BufferInput<StaticRegex>::search;
  using detail::BufferInput<StaticRegex>::test;
  using detail::BufferInput<StaticRegex>::contains;
  using detail::BufferInput<StaticRegex>::operator();
  using detail::BufferInput<StaticRegex>::find_all;

  constexpr StaticMatch<P> match(rexc::View text) const;
  constexpr StaticMatch<P> prefix(rexc::View text) const;
  constexpr StaticMatch<P> search(rexc::View text, size_t start = 0) const;
  constexpr detail::Range<StaticRegex> find_all(rexc::View text) const;
  constexpr bool test(rexc::View text) const;

  constexpr bool contains(rexc::View text) const { return bool(search(text)); }

  constexpr bool operator()(rexc::View text) const;
  static constexpr size_t capture_count();

 private:
  friend struct detail::Range<StaticRegex>;
  static constexpr auto& program = detail::program<P>;
  static constexpr bool history_only = detail::History::supports(program);
  static constexpr bool anchored =
      program.code[program.entry].op == detail::Op::begin &&
      !program.code[program.entry].a;
  static constexpr detail::RunChoices runs{program};
  static constexpr auto choices = [] {
    detail::ChoiceWindow plan{};
    if (plan.build(program)) return base::Option{plan};
    return base::Option<detail::ChoiceWindow>{};
  }();
  static constexpr auto branches = [] {
    int pc = program.entry;
    while (program.code[pc].op == detail::Op::save && !(program.code[pc].a & 1))
      pc = program.code[pc].b;
    detail::BranchFilter plan{};
    if (plan.build(program, pc)) return base::Option{plan};
    return base::Option<detail::BranchFilter>{};
  }();
  static constexpr auto universal = detail::SpanPlan::universal(program);
  static constexpr auto chain = [] {
    detail::BasicChain<true> plan{};
    if (plan.build(program)) return base::Option{plan};
    return base::Option<detail::BasicChain<true>>{};
  }();
  // An acyclic program cannot consume more bytes than it has byte
  // instructions. Only reject excess input if all paths require EOF.
  static constexpr bool bounded = [] {
    if (!anchored || program.code[1].op != detail::Op::end || program.code[1].a)
      return false;
    for (size_t i = 2; i < program.code.size(); ++i) {
      auto n = program.code[i];
      if (!n.b || size_t(n.b) >= i) return false;
      if ((n.op == detail::Op::alt || n.op == detail::Op::lazy) &&
          (!n.a || size_t(n.a) >= i))
        return false;
    }
    return true;
  }();
  static constexpr detail::Alternatives alternatives{program};
  static constexpr detail::ClassRun class_run{program};
  static constexpr detail::Sequence sequence{program};
  static constexpr detail::Suffix suffix{program};
  static constexpr detail::Window window{program};
  static constexpr detail::SpanPlan spans{program};
  static constexpr auto cycle = detail::SpanPlan::cycle(program, [](int set) {
    detail::Interval r(program.sets[set]);
    return r.lo == r.hi ? unsigned(r.lo) : ~0u;
  });
  static constexpr detail::Delimited delimited{program};
  static constexpr detail::GreedyWindow greedy{program};
  static constexpr detail::UniformRepeat repeat{program};
  static constexpr detail::OptionalRun optional_run{program};
  static constexpr auto required = [] {
    detail::Required plan;
    // A mandatory leading predicate at offset zero is already a cheap
    // filter. Scan for an interior byte only after a variable prefix.
    constexpr auto first = program.code[program.code[program.entry].b].op;
    constexpr bool useful =
        anchored ? first == detail::Op::alt || first == detail::Op::lazy
                 : program.names.size() > 1;
    if constexpr (useful && !program.straight &&
                  program.code.size() <= detail::limit && !chain.has_value())
      plan.build(
          program, [](int i) { return detail::Interval(program.sets[i]); },
          [](int i) { return program.sets[i]; });
    return plan;
  }();
  static constexpr auto word_edge = [] {
    detail::EdgeScan edge;
    if constexpr (program.code[program.entry].op == detail::Op::boundary &&
                  program.code.size() <= detail::limit)
      edge.build(program);
    return edge;
  }();
  static constexpr bool specialize = program.straight && program.length <= 32;
  // Large programs, multiline assertions and DFA overflow retain the
  // frozen instruction stream. No runtime parser or heap is needed.
  static constexpr bool threads =
      !specialize && !history_only && program.rows.empty();

  static constexpr void simulate_threads(rexc::View s, detail::Mode mode,
                                         size_t start, detail::Capture* out) {
    if (start > s.size() || s.size() - start < program.min_bytes) return;
    constexpr auto count = program.code.size();
    size_t scratch[detail::bank_words(program.bank_size, program.names.size())];
    detail::Runner<base::remove_cvref_t<decltype(program)>, count,
                   program.names.size(), program.bank_size>
        runner{program, s, mode, scratch, out, start};
    constexpr detail::DualPrefix prefix(program);
    if constexpr (prefix.keys.ready) {
      if (!__builtin_is_constant_evaluated() && mode == detail::Mode::search) {
        runner.run(prefix);
        return;
      }
    }
    constexpr detail::LeadTail<P> tail;
    if constexpr (tail.width)
      runner.run(tail);
    else
      runner.run({});
  }

  static constexpr base::Option<size_t> bulk_count(rexc::View s) {
    if constexpr (program.empty_after)
      if (s.size() < program.empty_after) return s.size() + 1;
    if constexpr (optional_run.set >= 0)
      return optional_run.count(s, program.sets[optional_run.set]);
    if constexpr (class_run.head < 0 && class_run.tail >= 0)
      return detail::count_bytes(s, program.sets[class_run.tail]);
    return {};
  }

  [[gnu::always_inline]] constexpr void advance(
      rexc::View s, size_t start, StaticMatch<P>& m,
      detail::LiteralCursor& cursor) const {
    if constexpr (optional_run.set >= 0) {
      m.values[0] = optional_run.next(s, start, program.sets[optional_run.set],
                                      cursor.resume);
      return;
    }
    if constexpr (greedy.loop >= 0) {
      m.values[0] = greedy.search(program, s, start, cursor.resume);
      return;
    }
    if constexpr (threads) {
      m = search(s, start);
    } else {
      if constexpr (anchored) {
        // The only possible start was already considered by begin().
        m.values[0].reset();
        return;
      }
#if defined(REXC_DETAIL_AVX2)
      if constexpr (program.run_set >= 0 && program.minimum == 1) {
        if constexpr (detail::run_table<P>.ascii) {
          if (!__builtin_is_constant_evaluated()) {
            auto hit = cursor.run(s, start, detail::run_table<P>);
            if (hit.empty())
              m.values[0].reset();
            else
              m.values[0] = hit;
            return;
          }
        }
      }
#endif
      if constexpr (suffix.length == 3 && suffix.head < 0) {
        if (!__builtin_is_constant_evaluated()) {
          constexpr auto& table = detail::suffix_table<P>;
          m.values[0] = suffix.ending(s, start, cursor, table.data());
          return;
        }
      }
      if constexpr (specialize && program.length == 3 &&
                    program.names.size() == 1) {
        constexpr auto f = detail::fixed_filter(program);
        if constexpr (f.gap == 2 && f.middle >= 0 && !detail::fixed<P>.begin &&
                      !detail::fixed<P>.end) {
          if (!__builtin_is_constant_evaluated()) {
            constexpr char word[] = {char(f.byte), char(f.middle),
                                     char(f.second)};
            auto pos = cursor.next(s, start, word);
            if (pos == detail::View::npos)
              m.values[0].reset();
            else
              m.values[0] = s.substr(pos, 3);
            return;
          }
        }
      }
      m = search(s, start);
    }
  }

  constexpr StaticMatch<P> run(rexc::View, detail::Mode, size_t) const;
};

// A stateless expression with compile-time syntax and capture checks.
template <Literal Pattern>
inline constexpr StaticRegex<Pattern> regex{};

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::match(rexc::View text) const {
  if constexpr (cycle.has_value()) {
    if (cycle->match(text)) {
      StaticMatch<P> m;
      cycle->tags.apply(text, program.names.size(), m.values.data());
      return m;
    }
  }
  if constexpr (specialize) {
    StaticMatch<P> m;
    constexpr auto& plan = detail::fixed<P>;
    if (plan.full(text)) plan.capture(text, 0, m.values.data());
    return m;
  }
  return run(text, detail::Mode::full, 0);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::prefix(rexc::View text) const {
  return run(text, detail::Mode::prefix, 0);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::search(rexc::View text,
                                                size_t start) const {
  return run(text, detail::Mode::search, start);
}

template <Literal P>
constexpr detail::Range<StaticRegex<P>> StaticRegex<P>::find_all(
    rexc::View text) const {
  // Reject impossible lengths before constructing an iterator or entering
  // the capture matcher. Both ends are absolute for a bounded program.
  if constexpr (bounded) {
    if (text.size() < program.min_bytes || text.size() > program.length)
      return {};
  }
  return {*this, text};
}

template <Literal P>
constexpr bool StaticRegex<P>::operator()(rexc::View text) const {
  return test(text);
}

template <Literal P>
constexpr size_t StaticRegex<P>::capture_count() {
  return program.names.size() - 1;
}

template <Literal P>
constexpr bool StaticRegex<P>::test(rexc::View s) const {
  if constexpr (threads)
    return bool(run(s, detail::Mode::full, 0));
  else if constexpr (universal.has_value())
    return s.size() >= program.min_bytes;
  else if constexpr (history_only)
    return detail::history<P>.full(s);
  else if constexpr (specialize)
    return detail::fixed<P>.full(s);
  else if constexpr (class_run.head >= 0)
    return class_run.test(program, s);
  else
    return detail::test(program, s);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::run(rexc::View s, detail::Mode mode,
                                             size_t start) const {
  StaticMatch<P> m;
  if constexpr (optional_run.set >= 0) {
    if (start > s.size()) return m;
    size_t resume = 0;
    auto hit =
        optional_run.next(s, start, program.sets[optional_run.set], resume);
    if (mode != detail::Mode::full || hit.size() == s.size()) m.values[0] = hit;
    return m;
  }
  if constexpr (anchored) {
    if (start || s.size() < program.min_bytes ||
        (bounded && s.size() > program.length))
      return m;
  }
  if constexpr (greedy.loop >= 0) {
    if (mode == detail::Mode::search) {
      size_t resume = 0;
      m.values[0] = greedy.search(program, s, start, resume);
      return m;
    }
  }
  if constexpr (detail::WholeLines::eligible(program)) {
    if (mode == detail::Mode::search) {
      m.values[0] = detail::WholeLines::search(s, start, program.min_bytes != 0);
      return m;
    }
  }
  if constexpr (detail::ShortPaths<P>::eligible() && !alternatives.count &&
                !chain.has_value()) {
    if (mode == detail::Mode::search && (anchored || s.size() <= 64)) {
      detail::ShortPaths<P>::search(s, start, m.values.data());
      return m;
    }
  }
  if constexpr (anchored && !program.straight && !chain.has_value() &&
                detail::RecordPaths::eligible(program)) {
    if (mode == detail::Mode::search && !__builtin_is_constant_evaluated() &&
        s.size() <= 512 &&
        detail::RecordPaths::search(program, s, m.values.data()))
      return m;
  }
  if constexpr (repeat.id >= 0 && repeat.width > 32) {
    constexpr auto table = [] {
      detail::ClassRun t;
      for (int i = 0; i < 128; ++i)
        if (program.sets[repeat.id].has(i)) t.masks[i & 15] |= 1u << (i >> 4);
      return t;
    }();
    m.values[0] = repeat.bytes(s, start, mode, program.sets[repeat.id], table);
    return m;
  }
  if constexpr (required.byte >= 0) {
    if (!__builtin_is_constant_evaluated() && mode == detail::Mode::search &&
        !required.possible(s, start))
      return m;
  }
  if constexpr (program.code.size() >= 16 &&
                program.code[program.entry].op == detail::Op::boundary) {
    constexpr auto& words = detail::frozen_keywords<P>;
    if constexpr (words.count) {
      if (mode == detail::Mode::search) {
        size_t group = 0;
        m.values[0] = words.search(s, start, group, [](size_t) { return true; });
        if (group < m.values.size()) m.values[group] = m.values[0];
        return m;
      }
    }
  }
  if constexpr (word_edge.kind == detail::EdgeScan::word_run &&
                program.min_bytes == word_edge.length && word_edge.length >= 8) {
    if (!__builtin_is_constant_evaluated() && mode == detail::Mode::search &&
        !start) {
      detail::WordRuns::each(s, word_edge.length, [&](size_t i, size_t n) {
        m.values[0] = s.substr(i, n);
        return true;
      });
      return m;
    }
  }
  if constexpr ((word_edge.kind == detail::EdgeScan::word_run &&
                 program.min_bytes == word_edge.length) ||
                word_edge.kind == detail::EdgeScan::word_suffix ||
                word_edge.kind == detail::EdgeScan::between_words) {
    if (!__builtin_is_constant_evaluated() && mode == detail::Mode::search &&
        start <= s.size()) {
      m.values[0] = word_edge.search(program, s, start);
      return m;
    }
  }
  if constexpr (program.empty_after) {
    if (mode != detail::Mode::full && start <= s.size() &&
        s.size() - start < program.empty_after) {
      m.values[0] = s.substr(start, 0);
      return m;
    }
  }
  if constexpr (!specialize && !program.straight) {
    if constexpr (anchored && program.names.size() == 1) {
      constexpr detail::AnchoredTail check(program);
      if constexpr (check.loop >= 0) {
        if (!__builtin_is_constant_evaluated()) {
          if (check.accepts(program, s)) m.values[0] = s;
          return m;
        }
      }
    }
    constexpr detail::EndSuffix tail(program);
    if constexpr (tail.set >= 0) {
      if (mode == detail::Mode::search) {
        tail.search(program, s, start, m.values.data());
        return m;
      }
    }
    if (mode == detail::Mode::search && !__builtin_is_constant_evaluated()) {
      // Literal SIMD and fixed-window verification outrank more general
      // branch scans. Literal search is independent of the eager DFA.
      if constexpr (threads && program.names.size() == 1 &&
                    program.code.size() <= detail::limit && alternatives.count) {
        auto hit = alternatives.search(s, start);
        if (!hit.empty()) m.values[0] = hit;
        return m;
      }
      if constexpr (program.code.size() > detail::limit ||
                    program.names.size() > detail::inline_slots) {
        if constexpr (runs.maximum) {
          runs.search(program, s, start, m.values.data());
          return m;
        }
        if constexpr (detail::word_index<P>.count) {
          detail::word_index<P>.search(s, start, m.values.data());
          return m;
        }
      } else if constexpr (program.names.size() == 2 &&
                           program.code[program.entry].op != detail::Op::save) {
        if constexpr (choices.has_value()) {
          choices->search(s, start, m.values.data());
          return m;
        }
      }
      if constexpr (program.names.size() <= detail::inline_slots &&
                    program.code.size() <= detail::limit &&
                    (program.names.size() > 1 || threads)) {
        if constexpr ((threads || !window.length) && branches.has_value()) {
          if (start <= s.size())
            branches->search(program, s, start, m.values.data());
          return m;
        }
      }
    }
  }
  if constexpr (program.names.size() > 1 && !chain.has_value() &&
                detail::StaticLoop<detail::program<P>>::enabled) {
    if (!__builtin_is_constant_evaluated() && start <= s.size() &&
        s.size() - start >= 256 &&
        detail::StaticLoop<detail::program<P>>::run(s, mode, start,
                                                    m.values.data()))
      return m;
  }
  if constexpr (!threads && !program.straight && program.code.size() > 64) {
    if constexpr (detail::LeadTail<P>{}.width) {
      if (mode == detail::Mode::search) {
        simulate_threads(s, mode, start, m.values.data());
        return m;
      }
    }
  }
  if constexpr (threads) {
    simulate_threads(s, mode, start, m.values.data());
  } else if constexpr (universal.has_value()) {
    if (!start && s.size() >= program.min_bytes)
      universal->apply(s, program.names.size(), m.values.data());
  } else if constexpr (chain.has_value()) {
    if (chain->match(s, program.names.size(), m.values.data()) &&
        mode == detail::Mode::full && m.view().size() != s.size())
      return {};
  } else if constexpr (history_only) {
    if (mode == detail::Mode::full) {
      if (test(s)) m.values[0] = s;
    } else {
      auto hit = detail::history<P>.scan(s, start, mode == detail::Mode::search);
      if (!hit.empty()) m.values[0] = hit;
    }
  } else if constexpr (specialize) {
    constexpr auto& plan = detail::fixed<P>;
    if constexpr (class_run.head < 0 && class_run.tail >= 0 &&
                  detail::fixed_filter(program).byte < 0) {
      if (mode == detail::Mode::search) {
#if defined(REXC_DETAIL_AVX2)
        constexpr detail::RangePlusByte split(program.sets[class_run.tail]);
        if constexpr (split.extra >= 0 && class_run.starts.a < 0) {
          if (!__builtin_is_constant_evaluated()) {
            plan.capture(s, split.locate(s, start), m.values.data());
            return m;
          }
        }
#elif defined(REXC_DETAIL_NEON)
        constexpr detail::NarrowClass narrow(program.sets[class_run.tail]);
        if constexpr (narrow.lo < 256 && class_run.starts.a < 0) {
          if (!__builtin_is_constant_evaluated()) {
            plan.capture(s, narrow.locate(s, start), m.values.data());
            return m;
          }
        }
#endif
        plan.capture(s, class_run.locate(program, s, start), m.values.data());
        return m;
      }
    }
    plan.capture(s, plan.locate(s, mode, start), m.values.data());
  } else if constexpr (program.run_set >= 0) {
    detail::scan_class(detail::run_table<P>, program.minimum, s, mode, start,
                       m.values.data());
  } else if constexpr (program.straight) {
    constexpr auto filter = detail::fixed_filter(program);
    detail::straight_match(program, s, mode, start, m.values.data(), filter);
  } else if constexpr (window.length) {
    window.match(program, s, mode, start, m.values.data());
  } else if (mode == detail::Mode::search && delimited.length) {
    auto v = delimited.search(program, s, start);
    if (!v.empty()) m.values[0] = v;
  } else if (mode == detail::Mode::search && suffix.length) {
    auto v = suffix.search(program, s, start);
    if (!v.empty()) m.values[0] = v;
  } else if (mode == detail::Mode::search && alternatives.count) {
    auto v = alternatives.search(s, start);
    if (!v.empty()) m.values[0] = v;
  } else if (mode == detail::Mode::full && program.names.size() == 1) {
    if (test(s)) m.values[0] = s;
  } else {
    if constexpr (sequence.valid) {
      if (sequence.match(
              program, s, mode == detail::Mode::search,
              mode == detail::Mode::full, start, m.values.data(),
              [](auto& c) { return c.template unroll<detail::program<P>>(); }))
        return m;
    }
    if (mode == detail::Mode::full) {
      auto verify = [&] { return test(s); };
      if constexpr (!sequence.valid &&
                    spans.kind != detail::SpanPlan::fallback) {
        spans.match(program, s, m.values.data(), sequence.required, verify);
        return m;
      }
      if (detail::reject_captures(program, s, sequence.required, verify))
        return m;
    }
    detail::simulate<detail::bank_words(program.code.size(),
                                        program.names.size())>(
        program, s, mode, start, m.values.data(), sequence.candidate);
  }
  return m;
}

}  // namespace rexc::bytes

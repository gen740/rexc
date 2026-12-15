#pragma once
#include <array>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

#include "detail/chain.hh"
#include "detail/operations.hh"
#include "detail/scan_alternatives.hh"
#include "detail/span.hh"
#include "detail/static_paths.hh"
#include "detail/static_search.hh"
#include "detail/window.hh"

/*******************************************************************************
 * Public API
 ******************************************************************************/
namespace rexc {

template <std::size_t N>
struct Literal {
  char data[N];
  constexpr Literal(const char (&s)[N]);
  constexpr std::string_view view() const;
};

// Static expressions and matches
template <Literal P>
struct StaticMatch {
  static constexpr auto count = detail::program<P>.names.size();
  constexpr explicit operator bool() const;
  constexpr std::string_view view() const;
  template <std::size_t I>
  constexpr std::string_view group() const;
  template <Literal Name>
  constexpr std::string_view group() const;
  template <std::size_t I>
  constexpr std::string_view get() const;
  constexpr std::optional<std::string_view> operator[](std::size_t i) const;
  constexpr std::optional<std::string_view> operator[](
      std::string_view name) const;

 private:
  template <Literal>
  friend struct StaticRegex;
  std::array<detail::Capture, count> values{};
};

template <Literal P>
struct StaticRegex {
  constexpr StaticMatch<P> match(std::string_view text) const;
  constexpr StaticMatch<P> prefix(std::string_view text) const;
  constexpr StaticMatch<P> search(std::string_view text) const;
  constexpr StaticMatch<P> search_from(std::string_view text,
                                       std::size_t start) const;
  constexpr detail::Range<StaticRegex> find_all(std::string_view text) const;
  constexpr bool test(std::string_view text) const;
  constexpr bool operator()(std::string_view text) const;
  static constexpr std::size_t capture_count();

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
    if (plan.build(program)) return std::optional{plan};
    return std::optional<detail::ChoiceWindow>{};
  }();
  static constexpr auto branches = [] {
    int pc = program.entry;
    while (program.code[pc].op == detail::Op::save && !(program.code[pc].a & 1))
      pc = program.code[pc].b;
    detail::BranchFilter plan{};
    if (program.code[pc].op == detail::Op::alt && plan.collect(program, pc)) {
      plan.prepare(program);
      return std::optional{plan};
    }
    return std::optional<detail::BranchFilter>{};
  }();
  static constexpr auto universal = detail::SpanPlan::universal(program);
  static constexpr auto chain = [] {
    detail::BasicChain<true> plan{};
    if (plan.build(program)) return std::optional{plan};
    return std::optional<detail::BasicChain<true>>{};
  }();
  // An acyclic program cannot consume more bytes than it has byte
  // instructions. Only reject excess input if all paths require EOF.
  static constexpr bool bounded = [] {
    if (!anchored || program.code[1].op != detail::Op::end || program.code[1].a)
      return false;
    for (std::size_t i = 2; i < program.code.size(); ++i) {
      auto n = program.code[i];
      if (!n.b || std::size_t(n.b) >= i) return false;
      if ((n.op == detail::Op::alt || n.op == detail::Op::lazy) &&
          (!n.a || std::size_t(n.a) >= i))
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
  static constexpr detail::Delimited delimited{program};
  static constexpr detail::GreedyWindow greedy{program};
  static constexpr detail::UniformRepeat repeat{program};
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

  static constexpr void simulate_threads(std::string_view s, detail::Mode mode,
                                         std::size_t start,
                                         detail::Capture* out) {
    if (start > s.size() || s.size() - start < program.min_bytes) return;
    constexpr auto count = program.code.size();
    std::size_t scratch[4 * program.bank_size * program.names.size()];
    detail::Runner<std::remove_cvref_t<decltype(program)>, count,
                   program.names.size(), program.bank_size>
        runner{program, s, mode, scratch, out, start};
    constexpr detail::DualPrefix prefix(program);
    if constexpr (prefix.keys.ready) {
      if (!std::is_constant_evaluated() && mode == detail::Mode::search) {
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

  [[gnu::always_inline]] constexpr void advance(
      std::string_view s, size_t start, StaticMatch<P>& m,
      detail::LiteralCursor& cursor) const {
    if constexpr (greedy.loop >= 0) {
      m.values[0] = greedy.search(program, s, start, cursor.resume);
      return;
    }
    if constexpr (threads) {
      m = search_from(s, start);
    } else {
      if constexpr (anchored) {
        // The only possible start was already considered by begin().
        m.values[0].reset();
        return;
      }
#if defined(REXC_DETAIL_AVX2)
      if constexpr (program.run_set >= 0 && program.minimum == 1) {
        if constexpr (detail::run_table<P>.ascii) {
          if (!std::is_constant_evaluated()) {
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
        if (!std::is_constant_evaluated()) {
          constexpr auto& table = detail::suffix_table<P>;
          m.values[0] = suffix.ending(program, s, start, cursor, table);
          return;
        }
      }
      if constexpr (specialize && program.length == 3 &&
                    program.names.size() == 1) {
        constexpr auto f = detail::fixed_filter(program);
        if constexpr (f.gap == 2 && f.middle >= 0 && !detail::fixed<P>.begin &&
                      !detail::fixed<P>.end) {
          if (!std::is_constant_evaluated()) {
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
      m = search_from(s, start);
    }
  }

  constexpr StaticMatch<P> run(std::string_view, detail::Mode,
                               std::size_t) const;
};

// A stateless expression with compile-time syntax and capture checks.
template <Literal Pattern>
inline constexpr StaticRegex<Pattern> regex{};

/*******************************************************************************
 * Implementation
 ******************************************************************************/
template <std::size_t N>
constexpr Literal<N>::Literal(const char (&s)[N]) {
  std::copy_n(s, N, data);
}

template <std::size_t N>
constexpr std::string_view Literal<N>::view() const {
  return {data, N - 1};
}

template <Literal P>
constexpr StaticMatch<P>::operator bool() const {
  return values[0].has_value();
}

template <Literal P>
constexpr std::string_view StaticMatch<P>::view() const {
  return group<0>();
}

template <Literal P>
template <std::size_t I>
constexpr std::string_view StaticMatch<P>::group() const {
  static_assert(I < count, "capture index out of range");
  return values[I].value_or(std::string_view{});
}

template <Literal P>
template <Literal Name>
constexpr std::string_view StaticMatch<P>::group() const {
  constexpr auto i =
      detail::lookup(P.view(), detail::program<P>.names, Name.view());
  static_assert(i < count, "unknown capture name");
  return group<i>();
}

template <Literal P>
template <std::size_t I>
constexpr std::string_view StaticMatch<P>::get() const {
  return group<I>();
}

template <Literal P>
constexpr detail::Capture StaticMatch<P>::operator[](std::size_t i) const {
  return i < count ? values[i] : std::nullopt;
}

template <Literal P>
constexpr std::optional<std::string_view> StaticMatch<P>::operator[](
    std::string_view name) const {
  return (*this)[detail::lookup(P.view(), detail::program<P>.names, name)];
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::match(std::string_view text) const {
  if constexpr (specialize) {
    StaticMatch<P> m;
    constexpr auto& plan = detail::fixed<P>;
    if (plan.full(text)) plan.capture(text, 0, m.values.data());
    return m;
  }
  return run(text, detail::Mode::full, 0);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::prefix(std::string_view text) const {
  return run(text, detail::Mode::prefix, 0);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::search(std::string_view text) const {
  return search_from(text, 0);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::search_from(std::string_view text,
                                                     std::size_t start) const {
  return run(text, detail::Mode::search, start);
}

template <Literal P>
constexpr detail::Range<StaticRegex<P>> StaticRegex<P>::find_all(
    std::string_view text) const {
  // Reject impossible lengths before constructing an iterator or entering
  // the capture matcher. Both ends are absolute for a bounded program.
  if constexpr (bounded) {
    if (text.size() < program.min_bytes || text.size() > program.length)
      return {std::nullopt, text};
  }
  return {*this, text};
}

template <Literal P>
constexpr bool StaticRegex<P>::operator()(std::string_view text) const {
  return test(text);
}

template <Literal P>
constexpr std::size_t StaticRegex<P>::capture_count() {
  return program.names.size() - 1;
}

template <Literal P>
constexpr bool StaticRegex<P>::test(std::string_view s) const {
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
constexpr StaticMatch<P> StaticRegex<P>::run(std::string_view s,
                                             detail::Mode mode,
                                             std::size_t start) const {
  StaticMatch<P> m;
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
    if (mode == detail::Mode::search && !std::is_constant_evaluated() &&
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
    if (!std::is_constant_evaluated() && mode == detail::Mode::search &&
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
    if (!std::is_constant_evaluated() && mode == detail::Mode::search &&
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
    if (!std::is_constant_evaluated() && mode == detail::Mode::search &&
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
        if (!std::is_constant_evaluated()) {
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
    if (mode == detail::Mode::search && !std::is_constant_evaluated()) {
      // Literal SIMD and fixed-window verification outrank more general
      // branch scans. Literal search is independent of the eager DFA.
      if constexpr (threads && program.names.size() == 1 &&
                    program.code.size() <= detail::limit && alternatives.count) {
        auto hit = alternatives.search(s, start);
        if (!hit.empty()) m.values[0] = hit;
        return m;
      }
      if constexpr (program.code.size() > detail::limit ||
                    program.names.size() > 9) {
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
      if constexpr (program.names.size() <= 9 &&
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
          if (!std::is_constant_evaluated()) {
            plan.capture(s, split.locate(s, start), m.values.data());
            return m;
          }
        }
#elif defined(REXC_DETAIL_NEON)
        constexpr detail::NarrowClass narrow(program.sets[class_run.tail]);
        if constexpr (narrow.lo < 256 && class_run.starts.a < 0) {
          if (!std::is_constant_evaluated()) {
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
    detail::simulate<4 * program.code.size() * program.names.size()>(
        program, s, mode, start, m.values.data(), sequence.candidate);
  }
  return m;
}

}  // namespace rexc

namespace std {

template <rexc::Literal P>
struct tuple_size<rexc::StaticMatch<P>>
    : integral_constant<size_t, rexc::StaticMatch<P>::count> {};

template <size_t I, rexc::Literal P>
struct tuple_element<I, rexc::StaticMatch<P>> {
  using type = string_view;
};

}  // namespace std

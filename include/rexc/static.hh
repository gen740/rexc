#pragma once
#include <array>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

#include "detail/delimited.hh"
#include "detail/scan_alternatives.hh"
#include "detail/span.hh"
#include "detail/static_plan.hh"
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
  static_assert(!program.rows.empty() || detail::History::supports(program));
  static constexpr detail::Alternatives alternatives{program};
  static constexpr detail::ClassRun class_run{program};
  static constexpr detail::Sequence sequence{program};
  static constexpr detail::Suffix suffix{program};
  static constexpr detail::Window window{program};
  static constexpr detail::SpanPlan spans{program};
  static constexpr detail::Delimited delimited{program};
  static constexpr bool specialize = program.straight && program.length <= 32;

  [[gnu::always_inline]] constexpr void advance(
      std::string_view s, size_t start, StaticMatch<P>& m,
      detail::LiteralCursor& cursor) const {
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
        m.values[0] = suffix.ending(s, start, cursor, table);
        return;
      }
    }
    if constexpr (specialize && program.length == 3 &&
                  program.names.size() == 1) {
      constexpr auto f = detail::fixed_filter(program);
      if constexpr (f.gap == 2 && f.middle >= 0 && !detail::fixed<P>.begin &&
                    !detail::fixed<P>.end) {
        if (!std::is_constant_evaluated()) {
          constexpr char word[] = {char(f.byte), char(f.middle), char(f.second)};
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

  constexpr StaticMatch<P> run(std::string_view, detail::Mode,
                               std::size_t) const;
};

// A stateless expression with compile-time syntax and capture checks.
template <Literal Pattern>
inline constexpr StaticRegex<Pattern> regex{};

// Generic operations
template <class R>
constexpr auto match(const R& re, std::string_view text);

template <class R>
constexpr auto search(const R& re, std::string_view text);

template <class R>
constexpr auto prefix(const R& re, std::string_view text);

template <class R>
constexpr auto find_all(const R& re, std::string_view text);

template <class R>
constexpr bool test(const R& re, std::string_view text);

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
  if constexpr (program.rows.empty())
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
  if constexpr (program.rows.empty()) {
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

template <class R>
constexpr auto match(const R& re, std::string_view text) {
  return re.match(text);
}

template <class R>
constexpr auto search(const R& re, std::string_view text) {
  return re.search(text);
}

template <class R>
constexpr auto prefix(const R& re, std::string_view text) {
  return re.prefix(text);
}

template <class R>
constexpr auto find_all(const R& re, std::string_view text) {
  return re.find_all(text);
}

template <class R>
constexpr bool test(const R& re, std::string_view text) {
  return re.test(text);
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

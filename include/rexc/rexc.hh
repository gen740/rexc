#pragma once
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "detail/compiled.hh"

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
  static_assert(program.rows.size() > 0);
  static constexpr detail::Alternatives alternatives{program};
  static constexpr detail::ClassRun class_run{program};
  static constexpr detail::Sequence sequence{program};
  static constexpr detail::Suffix suffix{program};
  static constexpr detail::Window window{program};
  static constexpr detail::Delimited delimited{program};
  static constexpr bool specialize = program.straight && program.length <= 32;

  [[gnu::always_inline]] constexpr void advance(
      std::string_view s, size_t start, StaticMatch<P>& m,
      detail::LiteralCursor& cursor) const {
#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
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

// Runtime compilation and matching
enum class Backend { automatic, portable };
using JitStatus = detail::JitStatus;
class Result;

// Scratch space for large matches. Consume each match before reusing this
// object.
class Captures {
  friend class Regex;
  std::vector<std::size_t> scratch;
  std::vector<detail::Capture> values;
};

class Match {
  friend class Regex;
  std::shared_ptr<const detail::Compiled> owner;
  std::array<detail::Capture, 9> small{};
  std::vector<detail::Capture> large;
  const detail::Capture* borrowed = nullptr;

  explicit Match(detail::Capture hit) { small[0] = hit; }

  const detail::Capture& whole() const {
    if (borrowed) return borrowed[0];
    return large.empty() ? small[0] : large[0];
  }

 public:
  Match() = default;
  explicit operator bool() const;
  std::string_view view() const;
  std::optional<std::string_view> operator[](std::size_t i) const;
  std::optional<std::string_view> operator[](std::string_view name) const;
};

class Regex {
 public:
  Match match(std::string_view text) const;
  Match prefix(std::string_view text) const;
  Match search(std::string_view text) const;
  Match search(std::string_view text, Captures& caps) const;
  Match search_from(std::string_view text, std::size_t start) const;
  detail::Range<Regex> find_all(std::string_view text) const;
  bool test(std::string_view text) const;
  bool operator()(std::string_view text) const;

  std::size_t capture_count() const;
  std::size_t code_size() const;
  bool jit_enabled() const;
  JitStatus jit_status() const;

 private:
  friend struct detail::Range<Regex>;
  void advance(std::string_view text, std::size_t start, Match& current,
               detail::LiteralCursor& cursor) const;
  friend Result compile(std::string_view, Backend);
  std::shared_ptr<const detail::Compiled> data;
  explicit Regex(std::string_view pattern, Backend backend);
  Match run(std::string_view, detail::Mode, std::size_t,
            Captures* = nullptr) const;
};

class Result {
  friend Result compile(std::string_view, Backend);
  std::optional<Regex> value;
  Error failure{};

  Result(Regex r);
  Result(Error e);

 public:
  explicit operator bool() const;
  const Regex& operator*() const;
  const Regex* operator->() const;
  Error error() const;
};

[[nodiscard]] inline Result compile(std::string_view pattern,
                                    Backend backend = Backend::automatic);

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

inline Match::operator bool() const { return whole().has_value(); }

inline std::string_view Match::view() const {
  return whole().value_or(std::string_view{});
}

inline detail::Capture Match::operator[](std::size_t i) const {
  if (!owner) return i == 0 ? small[0] : std::nullopt;
  if (i >= owner->program.names.size()) return {};
  if (borrowed) return borrowed[i];
  return large.empty() ? small[i] : large[i];
}

inline detail::Capture Match::operator[](std::string_view name) const {
  if (!owner) return {};
  return (*this)[detail::lookup(owner->group_names, owner->program.names, name)];
}

inline Match Regex::match(std::string_view text) const {
  return run(text, detail::Mode::full, 0);
}

inline Match Regex::prefix(std::string_view text) const {
  return run(text, detail::Mode::prefix, 0);
}

inline Match Regex::search(std::string_view text) const {
  return search_from(text, 0);
}

inline Match Regex::search_from(std::string_view text, std::size_t start) const {
  if (data->rejects(text, start)) return {};
  if (data->simple == detail::Compiled::Simple::none)
    return run(text, detail::Mode::search, start);
  return Match(data->scan_simple(text, start));
}

inline void Regex::advance(std::string_view text, std::size_t start,
                           Match& current, detail::LiteralCursor& cursor) const {
  if (data->simple == detail::Compiled::Simple::none) {
    // A non-empty fixed window cannot match again at end of input.
    // Only clear inline results here. Larger capture banks use run().
    if (data->window.length && data->window.anchored) {
      current.small[0].reset();
      return;
    }
    if (start >= text.size() &&
        data->program.names.size() <= current.small.size() &&
        (data->window.length || data->sequence.end_run.length ||
         (data->program.straight && data->program.length))) {
      current.small[0].reset();
      return;
    }
    current = run(text, detail::Mode::search, start);
  } else if (start >= text.size())
    current.small[0].reset();
#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
  else if (data->simple == detail::Compiled::Simple::context ||
           data->simple == detail::Compiled::Simple::pair)
    current.small[0] = data->paired(text, start, cursor);
#endif
  else if (data->simple == detail::Compiled::Simple::ending)
    current.small[0] = data->suffix.ending(text, start, cursor, data->classes);
  else if (data->simple == detail::Compiled::Simple::triple ||
           data->simple == detail::Compiled::Simple::frequent_triple) {
    auto hit = cursor.next(text, start, data->literal);
    if (hit == detail::View::npos)
      current.small[0].reset();
    else
      current.small[0] = text.substr(hit, 3);
  } else
    current.small[0] = data->scan_simple(text, start);
}

inline detail::Range<Regex> Regex::find_all(std::string_view text) const {
  if (data->rejects(text, 0)) return {};
  return {*this, text};
}

inline bool Regex::operator()(std::string_view text) const { return test(text); }

inline Match Regex::search(std::string_view s, Captures& caps) const {
  return run(s, detail::Mode::search, 0, &caps);
}

inline std::size_t Regex::capture_count() const {
  return data->program.names.size() - 1;
}

inline std::size_t Regex::code_size() const { return data->native.size(); }

inline JitStatus Regex::jit_status() const { return data->native.status(); }

inline bool Regex::jit_enabled() const { return data->native.get() != nullptr; }

inline Result::Result(Regex r) : value(std::move(r)) {}

inline Result::Result(Error e) : failure(e) {}

inline Result::operator bool() const { return value.has_value(); }

inline const Regex& Result::operator*() const { return value.value(); }

inline const Regex* Result::operator->() const { return &value.value(); }

inline Error Result::error() const { return failure; }

template <Literal P>
constexpr bool StaticRegex<P>::test(std::string_view s) const {
  if constexpr (specialize) return detail::fixed<P>.full(s);
  if constexpr (class_run.head >= 0) return class_run.test(program, s);
  return detail::test(program, s);
}

template <Literal P>
constexpr StaticMatch<P> StaticRegex<P>::run(std::string_view s,
                                             detail::Mode mode,
                                             std::size_t start) const {
  StaticMatch<P> m;
  if constexpr (specialize) {
    constexpr auto& plan = detail::fixed<P>;
    if constexpr (class_run.head < 0 && class_run.tail >= 0 &&
                  detail::fixed_filter(program).byte < 0) {
      if (mode == detail::Mode::search) {
#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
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
  } else if (window.length) {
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
    detail::simulate<4 * program.code.size() * program.names.size()>(
        program, s, mode, start, m.values.data(), sequence.candidate);
  }
  return m;
}

inline Regex::Regex(std::string_view pattern, Backend backend)
    : data(std::make_shared<detail::Compiled>(pattern,
                                              backend == Backend::automatic)) {}

inline bool Regex::test(std::string_view s) const {
  if (detail::ClassRun::simd && data->run.head >= 0 && s.size() >= 9)
    return data->run.test(data->program, s);
  if (auto fn = data->native.get()) return fn(s.data(), s.size());
  if (data->direct.active) return data->direct.test(s);
  return detail::test(data->program, s);
}

inline Match Regex::run(std::string_view s, detail::Mode mode, std::size_t start,
                        Captures* caps) const {
  Match m;
  const auto& p = data->program;
  if (data->window.length) {
    data->window.match(p, s, mode, start, m.small.data());
    if (m.small[0]) m.owner = data;
    return m;
  }
  auto n = p.names.size();
  if (n > 1) m.owner = data;
  if (mode == detail::Mode::full &&
      (n == 1 || (p.straight && n <= m.small.size()))) {
    if (test(s)) {
      m.small[0] = s;
      for (size_t i = 1; i < n; ++i) {
        auto pos = data->offsets[2 * i];
        if (pos != std::string_view::npos)
          m.small[i] = s.substr(pos, data->offsets[2 * i + 1] - pos);
      }
    }
  } else if (data->direct.run) {
    detail::scan_class(data->direct.ranges[0], data->direct.length, s, mode,
                       start, m.small.data());
  } else if (data->direct.active) {
    auto& plan = data->direct;
    if (s.size() < plan.length) return m;
    auto last =
        mode == detail::Mode::search && !plan.begin ? s.size() - plan.length : 0;
    if (plan.end) start = std::max(start, s.size() - plan.length);
    for (; start <= last; ++start) {
      start = data->filter.next(s, start, last);
      if (start == std::string_view::npos) break;
      auto candidate = s.substr(start, plan.length);
      if (!test(candidate)) continue;
      m.small[0] = candidate;
      for (size_t i = 1; i < n; ++i) {
        auto pos = data->offsets[i * 2];
        m.small[i] = candidate.substr(pos, data->offsets[i * 2 + 1] - pos);
      }
      break;
    }
  } else if (mode == detail::Mode::search && data->run.head < 0 &&
             data->run.tail >= 0 && p.straight && data->filter.byte < 0) {
    auto pos = data->run.locate(p, s, start);
    if (pos != std::string_view::npos) m.small[0] = s.substr(pos, 1);
  } else if (mode == detail::Mode::search && data->delimited.length) {
    auto v = data->delimited.search(p, s, start);
    if (!v.empty()) m.small[0] = v;
  } else if (mode == detail::Mode::search && data->suffix.length) {
    auto v = data->suffix.search(p, s, start);
    if (!v.empty()) m.small[0] = v;
  } else if (mode == detail::Mode::search && data->alternatives.count) {
    auto v = data->alternatives.search(s, start);
    if (!v.empty()) m.small[0] = v;
  } else if (p.run_set >= 0) {
    detail::scan_run(p, s, mode, start, m.small.data());
  } else if (n <= m.small.size() && p.straight) {
    detail::straight_match(p, s, mode, start, m.small.data(), data->filter);
  } else if (n <= m.small.size()) {
    if (data->sequence.match(p, s, mode == detail::Mode::search,
                             mode == detail::Mode::full, start, m.small.data(),
                             [&](auto& c) { return c.interpret(p); }))
      return m;
    detail::simulate<4 * detail::limit * 9>(p, s, mode, start, m.small.data(),
                                            data->sequence.candidate);
  } else {
    Captures local;
    auto& storage = caps ? *caps : local;
    storage.scratch.resize(4 * p.code.size() * n);
    storage.values.assign(n, std::nullopt);
    detail::execute(p, s, mode, start, storage.scratch.data(),
                    storage.values.data());
    if (caps)
      m.borrowed = storage.values.data();
    else
      m.large = std::move(storage.values);
  }
  return m;
}

inline Result compile(std::string_view pattern, Backend backend) {
  try {
    return Regex(pattern, backend);
  } catch (Error e) {
    return e;
  }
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

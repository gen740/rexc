#pragma once
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "detail/jit.hh"
#include "detail/run.hh"

/*******************************************************************************
 * Public API
 ******************************************************************************/
namespace rexc {

template <std::size_t N>
struct Literal {
  char data[N];

  constexpr Literal(const char (&s)[N]) { std::copy_n(s, N, data); }

  constexpr std::string_view view() const { return {data, N - 1}; }
};
template <Literal Pattern>
struct StaticRegex;
template <Literal Pattern>
struct StaticMatch;
// A stateless expression whose pattern and capture names are checked at compile
// time.
template <Literal Pattern>
inline constexpr StaticRegex<Pattern> regex{};
class Match;
class Captures;
class Regex;
class Result;
// The portable backend skips native code generation but may still use SIMD.
enum class Backend { automatic, portable };
[[nodiscard]] inline Result compile(std::string_view pattern,
                                    Backend backend = Backend::automatic);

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

/*******************************************************************************
 * Implementation
 ******************************************************************************/
namespace detail {

struct Shape {
  size_t names, sets, code, rows, edges;
};

template <Literal P>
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

template <Literal P>
inline constexpr Frozen<shape<P>()> program{Compiler{P.view()}.build()};

// Specialize small fixed-width patterns into independent byte tests.
// Positions of captures (including the last iteration of a repeated
// group) can be resolved at compile time.
template <Literal P>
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

  constexpr size_t locate(View s, Mode mode, size_t start) const {
    if (!possible || s.size() < p.length ||
        (mode == Mode::full && s.size() != p.length))
      return View::npos;
    auto last = mode == Mode::search && !begin ? s.size() - p.length : 0;
    if (end) start = std::max(start, s.size() - p.length);
    constexpr auto filter = fixed_filter(p);
    for (; start <= last; ++start) {
      if (mode == Mode::search && !begin && !end) {
        start = filter.next(s, start, last);
        if (start == View::npos) return start;
      }
      if (accepts(s, start, std::make_index_sequence<p.length>{})) return start;
    }
    return View::npos;
  }

  constexpr void capture(View s, size_t pos, Capture* out) const {
    if (pos == View::npos) return;
    out[0] = s.substr(pos, p.length);
    for (size_t i = 2; i < offsets.size(); i += 2)
      if (offsets[i] != View::npos)
        out[i / 2] = s.substr(pos + offsets[i], offsets[i + 1] - offsets[i]);
  }
};

template <Literal P>
inline constexpr Fixed<P> fixed{};

struct Compiled {
  std::string group_names;
  Program program;
  Native native;
  Direct direct;
  Filter filter;
  Alternatives alternatives;
  ClassRun run;
  Sequence sequence;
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

  explicit Compiled(View s, Backend backend) {
    Compiler cursor{s};
    if (direct.parse(cursor, filter, offsets)) {
      program.names = cursor.p.names;
      program.length = direct.length;
      save_names(s);
      if (backend == Backend::automatic) native.build(program, direct);
      return;
    }
    filter = {};
    program = Compiler{s}.build();
    save_names(s);
    alternatives = Alternatives(program);
    run = ClassRun(program);
    if (!program.straight) sequence = Sequence(program);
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
    if (backend == Backend::automatic) native.build(program, direct);
  }
};

}  // namespace detail

template <Literal P>
struct StaticMatch {
  static constexpr auto count = detail::program<P>.names.size();

 private:
  friend struct StaticRegex<P>;
  std::array<detail::Capture, count> values{};

 public:
  constexpr explicit operator bool() const { return values[0].has_value(); }

  constexpr std::string_view view() const { return group<0>(); }

  template <std::size_t I>
  constexpr std::string_view group() const {
    static_assert(I < count, "capture index out of range");
    return values[I].value_or(std::string_view{});
  }

  template <Literal Name>
  constexpr std::string_view group() const {
    constexpr auto i =
        detail::lookup(P.view(), detail::program<P>.names, Name.view());
    static_assert(i < count, "unknown capture name");
    return group<i>();
  }

  template <std::size_t I>
  constexpr auto get() const {
    return group<I>();
  }

  constexpr detail::Capture operator[](std::size_t i) const {
    return i < count ? values[i] : std::nullopt;
  }

  constexpr std::optional<std::string_view> operator[](
      std::string_view name) const {
    return (*this)[detail::lookup(P.view(), detail::program<P>.names, name)];
  }
};

template <Literal P>
struct StaticRegex : detail::Operations<StaticRegex<P>> {
 private:
  friend struct detail::Operations<StaticRegex<P>>;
  static constexpr auto& program = detail::program<P>;
  static_assert(program.rows.size() > 0);
  static constexpr detail::Alternatives alternatives{program};
  static constexpr detail::ClassRun class_run{program};
  static constexpr detail::Sequence sequence{program};
  static constexpr bool specialize = program.straight && program.length <= 32;

 public:
  static constexpr std::size_t capture_count() {
    return program.names.size() - 1;
  }

  constexpr bool test(std::string_view s) const {
    if constexpr (specialize)
      return detail::fixed<P>.locate(s, detail::Mode::full, 0) !=
             std::string_view::npos;
    if constexpr (class_run.head >= 0) return class_run.test(program, s);
    return detail::test(program, s);
  }

 private:
  constexpr auto run(std::string_view s, detail::Mode mode,
                     std::size_t start) const {
    StaticMatch<P> m;
    if constexpr (specialize) {
      constexpr auto& plan = detail::fixed<P>;
      plan.capture(s, plan.locate(s, mode, start), m.values.data());
    } else if constexpr (program.run_set >= 0) {
      detail::scan_run(program, s, mode, start, m.values.data());
    } else if constexpr (program.straight) {
      constexpr auto filter = detail::fixed_filter(program);
      detail::straight_match(program, s, mode, start, m.values.data(), filter);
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
};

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

 public:
  explicit operator bool() const { return (*this)[0].has_value(); }

  std::string_view view() const {
    return (*this)[0].value_or(std::string_view{});
  }

  detail::Capture operator[](std::size_t i) const {
    if (!owner || i >= owner->program.names.size()) return {};
    if (borrowed) return borrowed[i];
    return large.empty() ? small[i] : large[i];
  }

  detail::Capture operator[](std::string_view name) const {
    if (!owner) return {};
    return (
        *this)[detail::lookup(owner->group_names, owner->program.names, name)];
  }
};

class Regex : public detail::Operations<Regex> {
  friend Result compile(std::string_view, Backend);
  std::shared_ptr<const detail::Compiled> data;

  explicit Regex(std::string_view s, Backend backend)
      : data(std::make_shared<detail::Compiled>(s, backend)) {}

 public:
  std::size_t capture_count() const { return data->program.names.size() - 1; }

  std::size_t code_size() const { return data->native.size(); }

  bool jit_enabled() const { return data->native.get() != nullptr; }

  bool test(std::string_view s) const {
    if (detail::ClassRun::simd && data->run.head >= 0 && s.size() >= 9)
      return data->run.test(data->program, s);
    if (auto fn = data->native.get()) return fn(s.data(), s.size());
    if (data->direct.active) return data->direct.test(s);
    return detail::test(data->program, s);
  }

  using detail::Operations<Regex>::search;

  Match search(std::string_view s, Captures& caps) const {
    return run(s, detail::Mode::search, 0, &caps);
  }

 private:
  friend struct detail::Operations<Regex>;

  Match run(std::string_view s, detail::Mode mode, std::size_t start,
            Captures* caps = nullptr) const {
    Match m;
    m.owner = data;
    const auto& p = data->program;
    auto n = p.names.size();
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
      auto last = mode == detail::Mode::search && !plan.begin
                      ? s.size() - plan.length
                      : 0;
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
};

class Result {
  friend Result compile(std::string_view, Backend);
  std::optional<Regex> value;
  Error failure{};

  Result(Regex r) : value(std::move(r)) {}

  Result(Error e) : failure(e) {}

 public:
  explicit operator bool() const { return value.has_value(); }

  const Regex& operator*() const { return value.value(); }

  const Regex* operator->() const { return &value.value(); }

  Error error() const { return failure; }
};

inline Result compile(std::string_view pattern, Backend backend) {
  try {
    return Regex(pattern, backend);
  } catch (Error e) {
    return e;
  }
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

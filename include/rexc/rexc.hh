#pragma once
#include <memory>
#include <string>
#include <vector>

#include "detail/compiled.hh"
#include "static.hh"

namespace rexc {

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
#if defined(REXC_DETAIL_AVX2)
  else if (data->simple == detail::Compiled::Simple::run &&
           data->run.head >= 0 && data->program.minimum == 1) {
    struct RunMask {
      const unsigned char* masks;
      const detail::Bits& members;

      bool has(unsigned char c) const { return members.has(c); }
    };

    auto hit =
        cursor.run(text, start,
                   RunMask{data->run.masks, data->program.sets[data->run.tail]});
    if (hit.empty())
      current.small[0].reset();
    else
      current.small[0] = hit;
  } else if (data->simple == detail::Compiled::Simple::context ||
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

inline std::size_t Regex::code_size() const {
  return data->native.size() + (data->hot ? data->hot->bytes.load() : 0) +
         (data->tagged ? data->tagged->k.code.size() : 0);
}

inline JitStatus Regex::jit_status() const {
  return jit_enabled() ? JitStatus::ready : data->native.status();
}

inline bool Regex::jit_enabled() const { return code_size() != 0; }

inline Result::Result(Regex r) : value(std::move(r)) {}

inline Result::Result(Error e) : failure(e) {}

inline Result::operator bool() const { return value.has_value(); }

inline const Regex& Result::operator*() const { return value.value(); }

inline const Regex* Result::operator->() const { return &value.value(); }

inline Error Result::error() const { return failure; }

inline Regex::Regex(std::string_view pattern, Backend backend)
    : data(std::make_shared<detail::Compiled>(pattern,
                                              backend == Backend::automatic)) {}

inline bool Regex::test(std::string_view s) const {
  if (detail::ClassRun::simd && data->run.head >= 0 && s.size() >= 9)
    return data->run.test(data->program, s);
  if (auto fn = data->native.get()) {
    if (detail::repeated_prefix(data->program, s))
      return data->program.rows[detail::run_state(data->program, s)].accept;
    return fn(s.data(), s.size());
  }
  if (data->direct.active) return data->direct.test(s);
  if (data->large) return bool(run(s, detail::Mode::full, 0));
  return detail::test(data->program, s);
}

inline Match Regex::run(std::string_view s, detail::Mode mode, std::size_t start,
                        Captures* caps) const {
  Match m;
  const auto& p = data->program;
  if (data->sequence.end_run.length) {
    data->sequence.end_run.match(p, s, mode == detail::Mode::search, start,
                                 m.small.data());
    if (m.small[0]) m.owner = data;
    return m;
  }
  if (data->window.length) {
    data->window.match(p, s, mode, start, m.small.data(), data->native.get());
    if (m.small[0]) m.owner = data;
    return m;
  }
  auto n = p.names.size();
  if (n > 1 && mode == detail::Mode::full && !p.straight &&
      !data->sequence.valid && !data->tagged && !data->large) {
    auto verify = [&] { return test(s); };
    if (data->spans) {
      data->spans->match(p, s, m.small.data(), data->sequence.required, verify);
      if (m.small[0]) m.owner = data;
      return m;
    }
    if (detail::reject_captures(p, s, data->sequence.required, verify)) return m;
  }
  if (n > 1) m.owner = data;
  if (data->tagged && (n > 1 || mode != detail::Mode::full) &&
      data->tagged_match(s, mode, start, m.small.data()))
    return m;
  if (data->large) {
    Captures local;
    auto& storage = caps ? *caps : local;
    auto out = m.small.data();
    if (n > m.small.size()) {
      storage.values.assign(n, std::nullopt);
      out = storage.values.data();
    }
    data->large->run(p, s, mode, start, out, storage.scratch);
    if (n > m.small.size()) {
      if (caps)
        m.borrowed = out;
      else
        m.large = std::move(storage.values);
    }
    return m;
  }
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
  } else if (data->direct.active || data->verify_fixed) {
    auto& plan = data->direct;
    auto length = p.length;
    if (s.size() < length) return m;
    auto last = mode == detail::Mode::search && (!plan.active || !plan.begin)
                    ? s.size() - length
                    : 0;
    if (plan.active && plan.end) start = std::max(start, s.size() - length);
    for (; start <= last; ++start) {
      start = data->filter.next(s, start, last);
      if (start == std::string_view::npos) break;
      auto candidate = s.substr(start, length);
      if (!test(candidate)) continue;
      m.small[0] = candidate;
      for (size_t i = 1; i < n; ++i) {
        auto pos = data->offsets[i * 2];
        if (pos != std::string_view::npos)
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
    data->simulate(s, mode, start, m.small.data(),
                   caps ? &caps->scratch : nullptr);
  } else {
    Captures local;
    auto& storage = caps ? *caps : local;
    storage.scratch.resize(4 * p.code.size() * n);
    storage.values.assign(n, std::nullopt);
    detail::execute<true>(p, s, mode, start, storage.scratch.data(),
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

}  // namespace rexc

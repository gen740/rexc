#pragma once
#include <memory>
#include <string>
#include <vector>

#include "compiled.hh"
#include "frontier.hh"
#include "operations.hh"
#include "result.hh"

namespace rexc {

// Runtime compilation and matching
enum class Backend { automatic, no_jit };
using JitStatus = detail::JitStatus;

namespace detail {

struct Grep;

}

namespace bytes {

class Regex;
using Result = detail::CompileResult<Regex>;
class Match;

}  // namespace bytes

template <>
struct detail::RangeCursor<bytes::Regex> : detail::LiteralCursor {
  // A frontier caches pointers into its own rows. A copied iterator
  // continues with the regular ordered matcher.
  struct Cache {
    std::unique_ptr<detail::Frontier> filter;
    Cache() = default;

    Cache(const Cache&) {}

    Cache& operator=(const Cache&) {
      filter.reset();
      return *this;
    }

    Cache(Cache&&) = default;
    Cache& operator=(Cache&&) = default;
  } cache;

  detail::Bidirectional* scanner = nullptr;
  std::size_t window_end = 0;
  // Includes the current empty match and the final one at EOF.
  std::size_t empty_tail = 0;
  bool drain(std::optional<bytes::Match>& current);
  std::vector<std::size_t> scratch;
};

namespace bytes {

// Scratch space for large matches. Consume each match before reusing this
// object.
class Captures {
  friend class Regex;
  std::vector<std::size_t> scratch;
  std::vector<detail::Capture> values;
};

class Match {
  friend class Regex;
  friend struct detail::RangeCursor<Regex>;
  std::shared_ptr<const detail::Compiled> owner;
  std::array<detail::Capture, 9> small{};
  std::size_t single = 0;
  std::vector<detail::Capture> large;
  // An assertion-free scanner can prove the winning interval without
  // registers. Resolve a requested group against that interval only.
  bool deferred = false;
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

}  // namespace bytes

// The preferred branch can no longer fit. The empty alternative wins
// at every remaining offset, so advancing needs no engine dispatch.
[[gnu::always_inline]] inline bool detail::RangeCursor<bytes::Regex>::drain(
    std::optional<bytes::Match>& current) {
  if (!empty_tail) return false;
  if (--empty_tail)
    *current->small[0] = View(current->small[0]->data() + 1, 0);
  else
    current.reset();
  return true;
}

namespace bytes {

class Regex {
 public:
  Match match(std::string_view text) const;
  Match prefix(std::string_view text) const;
  Match search(std::string_view text, Captures& caps) const;
  Match search(std::string_view text, std::size_t start = 0) const;
  detail::Range<Regex> find_all(std::string_view text) const;
  bool contains(std::string_view text) const;
  bool test(std::string_view text) const;
  bool operator()(std::string_view text) const;

  std::size_t capture_count() const;
  std::size_t code_size() const;
  bool jit_enabled() const;
  JitStatus jit_status() const;

 private:
  friend class Match;
  friend struct detail::Grep;

  explicit Regex(std::shared_ptr<const detail::Compiled> plan)
      : data(std::move(plan)) {}
  friend struct detail::Range<Regex>;
  detail::Capture next_span(std::string_view text, std::size_t start,
                            detail::RangeCursor<Regex>& cursor) const;
  std::optional<std::size_t> bulk_count(std::string_view text) const;
  Match first(std::string_view text, detail::RangeCursor<Regex>& cursor) const;
  void advance(std::string_view text, std::size_t start, Match& current,
               detail::RangeCursor<Regex>& cursor) const;
  friend Result compile(std::string_view, Backend);
  std::shared_ptr<const detail::Compiled> data;
  explicit Regex(std::string_view pattern, Backend backend);
  Match run(std::string_view, detail::Mode, std::size_t,
            Captures* = nullptr) const;
};

[[nodiscard]] inline Result compile(std::string_view pattern,
                                    Backend backend = Backend::automatic);

inline Match::operator bool() const { return whole().has_value(); }

inline std::string_view Match::view() const {
  return whole().value_or(std::string_view{});
}

inline detail::Capture Match::operator[](std::size_t i) const {
  if (!owner) return i < small.size() && small[0] ? small[i] : std::nullopt;
  if (i >= owner->program.names.size()) return {};
  if (deferred && i) return Regex(owner).match(view())[i];
  if (single && i) return i == single ? small[0] : detail::Capture{};
  if (borrowed) return borrowed[i];
  if (large.empty()) return i < small.size() ? small[i] : detail::Capture{};
  return large[i];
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

inline Match Regex::search(std::string_view text, std::size_t start) const {
  if (data->rejects(text, start)) return {};
  if (data->simple == detail::Compiled::Simple::none) {
    if (data->window.length && data->group_names.empty()) {
      Match m;
      data->window.match(data->program, text, detail::Mode::search, start,
                         m.small.data(), data->native.get());
      return m;
    }
    return run(text, detail::Mode::search, start);
  }
  return Match(data->scan_simple(text, start));
}

inline detail::Capture Regex::next_span(
    std::string_view text, std::size_t start,
    detail::RangeCursor<Regex>& cursor) const {
  if (text.size() - start < data->program.min_bytes) return {};
  return cursor.scanner->next(data->program, text, start, cursor.window_end,
                              [&](detail::View window) -> detail::Capture {
                                auto hit = search(window);
                                if (!hit) return {};
                                return hit.view();
                              });
}

inline std::optional<std::size_t> Regex::bulk_count(
    std::string_view text) const {
  if (text.size() < data->empty_after) return text.size() + 1;
  if (data->simple == detail::Compiled::Simple::byte_class)
    return detail::count_bytes(text, data->program.sets[data->run.tail]);
  const auto& direct = data->direct;
  if (direct.active && direct.length == 1 && !direct.begin && !direct.end &&
      !direct.run) {
    detail::Bits set;
    set.range(direct.ranges[0].lo, direct.ranges[0].hi);
    return detail::count_bytes(text, set);
  }
  if (data->edge.kind == detail::EdgeScan::word_run) {
    size_t n = 0;
    detail::WordRuns::each(text, data->edge.length, [&](size_t, size_t) {
      ++n;
      return false;
    });
    return n;
  }
  return {};
}

inline Match Regex::first(std::string_view text,
                          detail::RangeCursor<Regex>& cursor) const {
  const auto& p = data->program;
  if (text.size() < data->empty_after) {
    cursor.empty_tail = text.size() + 1;
    return Match(text.substr(0, 0));
  }
  if (data->large && data->large->entry && p.code.size() > 4096 && p.min_bytes &&
      text.size() >= 4096) {
    cursor.cache.filter =
        std::make_unique<detail::Frontier>(p, *data->large->entry);
    auto pos = cursor.cache.filter->candidate(text, 0);
    if (pos == detail::View::npos) return {};
    return search(text, pos);
  }
  if (data->edge.kind == detail::EdgeScan::word_run)
    return Match(detail::WordRuns::next(text, 0, data->edge.length));
  if (data->simple == detail::Compiled::Simple::none) {
    cursor.scanner = data->scanner();
    if (cursor.scanner) {
      Match m(next_span(text, 0, cursor));
      if (m && p.names.size() > 1) {
        m.owner = data;
        m.deferred = true;
      }
      return m;
    }
  }
  return search(text);
}

inline void Regex::advance(std::string_view text, std::size_t start,
                           Match& current,
                           detail::RangeCursor<Regex>& cursor) const {
  if (data->edge.kind == detail::EdgeScan::word_run) {
    current.small[0] = detail::WordRuns::next(text, start, data->edge.length);
    return;
  }
  if (data->simple == detail::Compiled::Simple::none) {
    if (cursor.scanner) {
      current.small[0] = next_span(text, start, cursor);
      return;
    }
    if (data->empty_after && text.size() - start < data->empty_after) {
      cursor.empty_tail = text.size() - start + 1;
      current = Match(text.substr(start, 0));
      return;
    }
    if (data->fixed_pair || data->sparse.ascii >= 0) {
      current = search(text, start);
      return;
    }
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
    if (data->engine.get<detail::TokenDfa>()) {
      current = run(text, detail::Mode::search, start);
      return;
    }
    if (auto keywords = data->engine.get<detail::Keywords>()) {
      current.small[0] = keywords->search(text, start, current.single,
                                          [](size_t) { return true; });
      return;
    }
    if (data->large && data->program.code.size() > detail::limit) {
      // A range owns each result, so a copy taken by the caller remains
      // valid after increment. Only the thread banks are iterator-local.
      auto n = data->program.names.size();
      auto out =
          current.large.empty() ? current.small.data() : current.large.data();
      std::fill_n(out, n, detail::Capture{});
      if (start > text.size() || text.size() - start < data->program.min_bytes)
        return;
      if (cursor.cache.filter) {
        start = cursor.cache.filter->candidate(text, start);
        if (start == detail::View::npos) return;
      }
      auto mode = detail::Mode::search;
      if (auto scanner = data->scanner()) {
        detail::Capture hit;
        if (scanner->search(data->program, text, start, hit)) {
          if (!hit || n == 1) {
            out[0] = hit;
            return;
          }
          mode = detail::Mode::full;
          text = *hit;
          start = 0;
        }
      }
      data->large->run(data->program, text, mode, start, out, cursor.scratch);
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
  else if (data->simple == detail::Compiled::Simple::edge &&
           data->edge.kind == detail::EdgeScan::fallback_run)
    current.small[0] =
        data->edge.greedy(data->program, text, start, cursor.resume);
  else if (data->simple == detail::Compiled::Simple::ending)
    current.small[0] =
        data->suffix.ending(data->program, text, start, cursor, data->classes);
  else if (data->simple == detail::Compiled::Simple::triple ||
           data->simple == detail::Compiled::Simple::frequent_triple ||
           data->simple == detail::Compiled::Simple::folded_triple) {
    auto hit = data->simple == detail::Compiled::Simple::folded_triple
                   ? cursor.next<true>(text, start, data->literal)
                   : cursor.next(text, start, data->literal);
    if (hit == detail::View::npos)
      current.small[0].reset();
    else
      current.small[0] = text.substr(hit, 3);
  } else
    current.small[0] = data->scan_simple(text, start);
}

inline detail::Range<Regex> Regex::find_all(std::string_view text) const {
  if (data->rejects(text, 0) || text.size() < data->program.min_bytes ||
      (data->final_range.hi >= 0 &&
       detail::next_in(text, 0, data->final_range) == detail::View::npos))
    return {};
  return {*this, text};
}

inline bool Regex::contains(std::string_view text) const {
  if (text.size() < data->program.min_bytes || data->rejects(text, 0))
    return false;
  if (data->direct.active && !data->direct.length && !data->direct.run &&
      !(data->direct.begin && data->direct.end))
    return true;
  if (data->separator.byte >= 0) return data->separator.contains(text);
  if (data->edge.kind == detail::EdgeScan::word_run)
    return detail::WordRuns::each(text, data->edge.length,
                                  [](size_t, size_t) { return true; });
  if (auto branches = data->engine.get<detail::BranchFilter>()) {
    auto start = branches->candidate(data->program, text);
    if (start == detail::View::npos) return false;
    detail::Capture out[9];
    branches->search(data->program, text, start, out);
    return bool(out[0]);
  }
  if (!data->prefilter.required.possible(text, 0)) return false;
  return bool(search(text));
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
         (data->one_pass && data->one_pass->native
              ? data->one_pass->native->k.code.size()
              : 0) +
         (data->tagged ? data->tagged->k.code.size() : 0);
}

inline JitStatus Regex::jit_status() const {
  return jit_enabled() ? JitStatus::ready : data->native.status();
}

inline bool Regex::jit_enabled() const { return code_size() != 0; }

inline Regex::Regex(std::string_view pattern, Backend backend)
    : data(std::make_shared<detail::Compiled>(pattern,
                                              backend == Backend::automatic)) {}

inline bool Regex::test(std::string_view s) const {
  if (data->run_max) return bool(data->counted(s, detail::Mode::full, 0));
  if (detail::ClassRun::simd && data->run.head >= 0 && s.size() >= 9)
    return data->run.test(data->program, s);
  if (auto fn = data->native.get()) {
    if (detail::repeated_prefix(data->program, s))
      return data->program.rows[detail::run_state(data->program, s)].accept;
    return fn(s.data(), s.size());
  }
  if (data->direct.active) return data->direct.test(s);
  if (data->compact) {
    auto& p = data->program;
    if (s.size() != p.length) return false;
    size_t i = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b)
      if (!p.sets[p.code[pc].a].has(static_cast<unsigned char>(s[i++])))
        return false;
    return true;
  }
  if (auto keys = data->engine.get<detail::KeyChoices>();
      keys && data->program.rows.empty())
    return bool(keys->anchored(data->program, s, true));
  if (data->alternatives.count)
    return bool(data->alternatives.anchored(s, true));
  if (data->large) return bool(run(s, detail::Mode::full, 0));
  return detail::test(data->program, s);
}

inline Match Regex::run(std::string_view s, detail::Mode mode, std::size_t start,
                        Captures* caps) const {
  Match m;
  const auto& p = data->program;
  if (data->run_max) return Match(data->counted(s, mode, start));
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
  if (start > s.size() || s.size() - start < p.min_bytes) return m;
  if (mode == detail::Mode::search) {
    if (data->empty_after && s.size() - start < data->empty_after)
      return Match(s.substr(start, 0));
    if (data->chain) {
      if (!start && data->chain->match(s, n, m.small.data())) m.owner = data;
      return m;
    }
    if (data->word_choices &&
        (!start || !detail::word(static_cast<unsigned char>(s[start - 1])))) {
      auto& plan = *data->word_choices;
      detail::WordRuns::each(
          s.substr(start), plan.minimum, [&](size_t i, size_t len) {
            if (len >= detail::limit || !plan.group[len]) return false;
            m.small[plan.group[len]] = m.small[0] = s.substr(start + i, len);
            m.owner = data;
            return true;
          });
      return m;
    }
    if (data->sparse.ascii >= 0)
      return Match(data->sparse.search(p, s.substr(start)));
    if (data->fixed_pair)
      return Match(data->fixed_pair->search(p, data->classes, s.substr(start)));
  }
  if (auto scanner = mode == detail::Mode::search ? data->scanner() : nullptr) {
    detail::Capture hit;
    if (scanner->search(p, s, start, hit)) {
      if (!hit || n == 1) return Match(hit);
      s = *hit;
      mode = detail::Mode::full;
      start = 0;
    }
  }
  if (data->one_pass &&
      (data->one_pass->anchored || mode == detail::Mode::full)) {
    if (start) return m;
    auto out = m.small.data();
    if (n > m.small.size()) {
      auto& storage = caps ? caps->values : m.large;
      storage.assign(n, {});
      out = storage.data();
    }
    if (data->one_pass->match(p, s, out)) {
      if (n > m.small.size()) {
        if (caps) m.borrowed = out;
        m.owner = data;
      } else if (!data->group_names.empty())
        m.owner = data;
      return m;
    }
    if (!data->one_pass->speculative) return m;
  }
  if (mode == detail::Mode::search && data->whole_search) {
    if (!start && test(s)) m.small[0] = s;
    return m;
  }
  if (mode == detail::Mode::search && data->line_search) {
    if (start && s[start - 1] != '\n') {
      start = s.find('\n', start);
      if (start == detail::View::npos) return m;
      ++start;
    }
    m.small[0] = s.substr(start, s.find('\n', start) - start);
    return m;
  }
  if (auto tokens = data->engine.get<detail::TokenDfa>();
      mode == detail::Mode::search && tokens) {
    if (tokens->search(p, s, start, m.small[0], m.single)) {
      m.owner = data;
      return m;
    }
    m.single = 0;
  }
  if (auto fixed = data->engine.get<detail::FixedMask>();
      mode == detail::Mode::search && fixed)
    return Match(fixed->search(s, start));
  if (data->alternatives.count) {
    if (mode == detail::Mode::search) return Match(data->scan_simple(s, start));
    return Match(data->alternatives.anchored(s, mode == detail::Mode::full));
  }
  if (auto keys = data->engine.get<detail::KeyChoices>()) {
    if (mode == detail::Mode::search) return Match(keys->search(p, s, start));
    if (p.rows.empty())
      return Match(keys->anchored(p, s, mode == detail::Mode::full));
  }
  if (auto keywords = data->engine.get<detail::Keywords>();
      mode == detail::Mode::search && keywords) {
    m.small[0] =
        keywords->search(s, start, m.single, [](size_t) { return true; });
    if (n > 1) m.owner = data;
    return m;
  }
  if (data->universal) {
    if (!start) {
      data->universal->apply(s, n, m.small.data());
      m.owner = data;
    }
    return m;
  }
  if (auto branches = data->engine.get<detail::BranchFilter>();
      mode == detail::Mode::search && branches) {
    branches->search(p, s, start, m.small.data());
    if (n > 1 && m.small[0]) m.owner = data;
    return m;
  }
  auto ordered = data->engine.get<detail::OrderedScan>();
  if (mode == detail::Mode::search && n == 1 && ordered &&
      ordered->search<false>(p, s, start, m.small.data()))
    return m;
  if (mode == detail::Mode::search && n > 1) {
    if (auto choice = data->engine.get<detail::ChoiceWindow>()) {
      choice->search(s, start, m.small.data());
      if (m.small[0]) m.owner = data;
      return m;
    }
    start = data->prefilter.next_candidate(s, start);
    if (start == detail::View::npos) return m;
    if (ordered && ordered->search<false>(p, s, start, m.small.data())) {
      if (m.small[0]) m.owner = data;
      return m;
    }
    if (!data->prefilter.possible_suffix(s, start, data->sequence.required))
      return m;
  }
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
    return Result{Regex(pattern, backend)};
  } catch (Error e) {
    return Result{e};
  }
}

}  // namespace bytes
}  // namespace rexc

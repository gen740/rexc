#pragma once
#include <memory>
#include <string>
#include <vector>

#include "detail/compiled.hh"
#include "detail/frontier.hh"
#include "detail/operations.hh"

namespace rexc {

// Runtime compilation and matching
enum class Backend { automatic, portable };
using JitStatus = detail::JitStatus;
class Result;
class Regex;

template <>
struct detail::RangeCursor<Regex> : detail::LiteralCursor {
  std::vector<std::size_t> scratch;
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
  std::size_t single = 0;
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
  template <class F>
  void for_each_span(std::string_view text, F emit) const;
  template <class F>
  void for_each_match(std::string_view text, Captures& caps, F emit) const;
  bool contains(std::string_view text) const;
  std::size_t count_matching_lines(std::string_view text) const;
  bool test(std::string_view text) const;
  bool operator()(std::string_view text) const;

  std::size_t capture_count() const;
  std::size_t code_size() const;
  bool jit_enabled() const;
  JitStatus jit_status() const;

 private:
  friend struct detail::Range<Regex>;
  void advance(std::string_view text, std::size_t start, Match& current,
               detail::RangeCursor<Regex>& cursor) const;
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
  if (!owner) return i < small.size() && small[0] ? small[i] : std::nullopt;
  if (i >= owner->program.names.size()) return {};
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

inline Match Regex::search(std::string_view text) const {
  return search_from(text, 0);
}

inline Match Regex::search_from(std::string_view text, std::size_t start) const {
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

inline void Regex::advance(std::string_view text, std::size_t start,
                           Match& current,
                           detail::RangeCursor<Regex>& cursor) const {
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
  if (data->rejects(text, 0)) return {};
  return {*this, text};
}

namespace detail {

// A mandatory byte can locate a candidate line even when the rest of
// the expression could consume a newline. Verify each such line once.
inline size_t matching_lines(View text, const auto& re, const Required& req) {
  size_t count = 0;
  const bool filter = req.byte >= 0 && req.byte < Required::digits &&
                      req.byte != '\n' && req.other < 0;
  while (!text.empty()) {
    size_t at = 0;
    if (filter) {
      for (;;) {
        at = text.find(char(req.byte), at);
        if (at == View::npos) return count;
        if (req.a.accepts(text, at + 1)) break;
        ++at;
      }
    }
    auto end = text.find('\n', at);
    auto line = text.substr(0, end);
    if (at) line.remove_prefix(line.rfind('\n', at) + 1);
    if (end != View::npos && line.ends_with('\r')) line.remove_suffix(1);
    count += re.contains(line);
    if (end == View::npos) break;
    text.remove_prefix(end + 1);
  }
  return count;
}

// Whole words cannot cross CR or LF. Count a line once even when it
// contains several hits, scanning disjoint gaps for line breaks.
inline size_t word_lines(View s, auto scan) {
  size_t total = 0, next = 0;
  scan([&](size_t start, size_t length) {
    if (start >= next) {
      ++total;
      auto end = s.find('\n', start + length);
      if (end == View::npos) return true;
      next = end + 1;
    }
    return false;
  });
  return total;
}

}  // namespace detail

inline size_t Regex::count_matching_lines(std::string_view text) const {
  if (data->edge.kind == detail::EdgeScan::word_run)
    return detail::word_lines(text, [&](auto emit) {
      detail::WordRuns::each(text, data->edge.length, emit);
    });
  return detail::matching_lines(text, *this, data->prefilter.required);
}

inline bool Regex::contains(std::string_view text) const {
  if (text.size() < data->program.min_bytes || data->rejects(text, 0))
    return false;
  if (data->direct.active && !data->direct.length && !data->direct.run &&
      !(data->direct.begin && data->direct.end))
    return true;
  if (data->separator.byte >= 0)
    return data->separator.each<true>(text, [](auto) {});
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

template <class F>
inline void Regex::for_each_span(std::string_view text, F emit) const {
  if (data->rejects(text, 0) || text.size() < data->program.min_bytes) return;
  using Simple = detail::Compiled::Simple;
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
  if (data->simple == Simple::context) {
    auto owner = data;
    detail::LiteralCursor cursor;
    size_t pos = 0;
    while (auto hit = owner->paired(text, pos, cursor)) {
      pos = size_t(hit->data() - text.data()) + hit->size();
      emit(*hit);
    }
    return;
  }
#endif
  // A fixed end-anchored expression or a disjoint trailing run can
  // produce at most one span. No iterator or match owner is needed.
  if (data->edge.kind == detail::EdgeScan::fixed) {
    if (auto hit = data->edge.search(data->program, text, 0)) emit(*hit);
    return;
  }
  if (data->sequence.end_run.length) {
    detail::Capture out[2];
    data->sequence.end_run.match(data->program, text, true, 0, out);
    if (out[0]) emit(*out[0]);
    return;
  }
  if (data->empty_after && text.size() < data->empty_after) {
    for (size_t i = 0; i <= text.size(); ++i) emit(text.substr(i, 0));
    return;
  }
  if (data->separator.byte >= 0) {
    auto owner = data;
    owner->separator.each<false>(text, emit);
    return;
  }
  if (auto tokens = data->engine.get<detail::TokenDfa>()) {
    // No capture owner is needed per token. If a row cannot be built,
    // resume normal search from the first unprocessed byte.
    auto self = *this;
    size_t pos = 0;
    while (pos < text.size()) {
      detail::Capture hit;
      size_t group;
      if (!tokens->search(self.data->program, text, pos, hit, group)) {
        auto m = self.search_from(text, pos);
        if (!m) break;
        hit = m.view();
      }
      if (!hit) break;
      pos = size_t(hit->data() - text.data()) + hit->size();
      emit(*hit);
    }
    return;
  }
  if (data->large && data->large->dictionary) {
    auto owner = data;
    owner->large->dictionary->each(text, emit);
    return;
  }
  // Keep capture-free searches independent of the number of capture
  // registers. If the probe runs out of space, retry only the current span.
  if (data->simple == Simple::none && data->large && data->large->entry &&
      data->program.min_bytes && text.size() <= 256) {
    auto self = *this;
    for (size_t pos = 0; pos < text.size();) {
      detail::Capture hit;
      if (!self.data->large->entry->probe<false>(self.data->program, text, pos,
                                                 &hit)) {
        auto m = self.search_from(text, pos);
        if (!m) break;
        hit = m.view();
      }
      if (!hit) break;
      pos = size_t(hit->data() - text.data()) + hit->size();
      emit(*hit);
    }
    return;
  }
  if (data->large && data->large->entry && data->program.code.size() > 4096 &&
      data->program.min_bytes && text.size() >= 4096) {
    auto owner = data;
    detail::Frontier filter(owner->program, *owner->large->entry);
    std::vector<size_t> scratch;
    std::vector<detail::Capture> out(owner->program.names.size());
    for (size_t pos = 0; pos < text.size();) {
      pos = filter.candidate(text, pos);
      if (pos == detail::View::npos) break;
      out[0].reset();
      owner->large->run(owner->program, text, detail::Mode::search, pos,
                        out.data(), scratch);
      if (!out[0]) break;
      auto v = *out[0];
      emit(v);
      pos = size_t(v.data() - text.data()) + v.size();
    }
    return;
  }
  if (data->sparse.ascii >= 0) {
    auto owner = data;
    owner->sparse.each(owner->program, text, emit);
    return;
  }
  if (data->edge.kind == detail::EdgeScan::word_run) {
    detail::WordRuns::each(text, data->edge.length, [&](size_t i, size_t n) {
      emit(text.substr(i, n));
      return false;
    });
    return;
  }
  if (data->simple == Simple::byte_class) {
    auto owner = data;
    owner->run.each(owner->program, text, emit);
    return;
  }
  if (data->simple == Simple::literal || data->simple == Simple::fixed_tail) {
    if (data->simple == Simple::literal && data->direct.length == 1) {
      // Keep the byte local across callbacks, which may replace the expression.
      const char c = data->literal[0];
      for (size_t pos = 0; pos < text.size(); ++pos) {
        pos = text.find(c, pos);
        if (pos == detail::View::npos) break;
        emit(text.substr(pos, 1));
      }
    } else {
      auto owner = data;
      size_t pos = 0;
      while (pos < text.size()) {
        auto hit = owner->scan_simple(text, pos);
        if (!hit) break;
        pos = size_t(hit->data() - text.data()) + hit->size();
        emit(*hit);
      }
    }
    return;
  }
  const auto& direct = data->direct;
  if (direct.active && direct.end && direct.length) {
    if (text.size() < direct.length ||
        (direct.begin && text.size() != direct.length))
      return;
    auto candidate = text.substr(text.size() - direct.length);
    if (test(candidate)) emit(candidate);
    return;
  }
  if (data->whole_search) {
    if (test(text)) emit(text);
    return;
  }
#if defined(REXC_DETAIL_AVX2)
  if (data->compact && text.size() >= 64) {
    auto owner = data;
    auto& p = owner->program;
    auto& f = owner->filter;
    auto a = _mm256_set1_epi8(char(f.byte)),
         b = _mm256_set1_epi8(char(f.second));
    auto mask = [&](size_t at) {
      auto ptr = text.data() + at + f.offset;
      auto eq = [&](const char* x, __m256i c) {
        return _mm256_cmpeq_epi8(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(x)), c);
      };
      return _mm256_and_si256(eq(ptr, a), eq(ptr + f.gap, b));
    };
    size_t start = 0, base = 0, last = text.size() - p.length;
    auto verify = [&](size_t at) {
      if (at < start) return;
      size_t i = at;
      for (int pc = p.entry; pc; pc = p.code[pc].b)
        if (!p.sets[p.code[pc].a].has(static_cast<unsigned char>(text[i++])))
          return;
      emit(text.substr(at, p.length));
      start = at + p.length;
    };
    for (; last - base >= 63;) {
      auto x = mask(base), y = mask(base + 32);
      if (_mm256_movemask_epi8(_mm256_or_si256(x, y))) {
        auto bits = std::uint64_t(unsigned(_mm256_movemask_epi8(x))) |
                    (std::uint64_t(unsigned(_mm256_movemask_epi8(y))) << 32);
        for (; bits; bits &= bits - 1) verify(base + std::countr_zero(bits));
      }
      base += 64;
      if (base > last) return;
    }
    for (; base <= last; ++base) verify(base);
    return;
  }
#endif
  if (data->fixed_pair) {
    auto owner = data;
    owner->fixed_pair->each(owner->program, owner->classes, text, emit);
    return;
  }
  if (data->window.anchored && data->window.length) {
    // There is at most one candidate, and its length is known. Verify
    // the window directly without creating the fixed-offset captures.
    auto view = text.substr(0, data->window.length);
    auto verify = data->native.get();
    if (verify ? verify(view.data(), view.size())
               : detail::test(data->program, view))
      emit(view);
    return;
  }
  if (auto scanner = data->scanner()) {
    auto self = *this;
    auto search_window = [&](std::string_view text) {
      auto start = scanner->each(self.data->program, text, emit);
      while (start < text.size()) {
        auto hit = self.search_from(text, start);
        if (!hit) break;
        auto view = hit.view();
        start = size_t(view.data() - text.data()) + view.size();
        emit(view);
      }
    };
    scanner->windows(text, search_window);
  } else {
    if (data->final_range.hi >= 0 &&
        detail::next_in(text, 0, data->final_range) == detail::View::npos)
      return;
    for (const auto& m : detail::Range<Regex>{*this, text}) emit(m.view());
  }
}

template <class F>
inline void Regex::for_each_match(std::string_view text, Captures& caps,
                                  F emit) const {
  if (text.size() < data->program.min_bytes) return;
  if (data->chain) {
    Match m;
    if (data->chain->match(text, data->program.names.size(), m.small.data())) {
      if (!data->group_names.empty()) m.owner = data;
      emit(m);
    }
    return;
  }
  if (!data->prefilter.required.possible(text, 0)) return;
  if (data->word_choices) {
    auto owner = data;
    auto& plan = *owner->word_choices;
    Match m;
    if (!owner->group_names.empty()) m.owner = owner;
    detail::WordRuns::each(text, plan.minimum, [&](size_t pos, size_t length) {
      if (length < detail::limit && plan.group[length]) {
        auto id = plan.group[length];
        m.small[id] = m.small[0] = text.substr(pos, length);
        emit(static_cast<const Match&>(m));
        m.small[id].reset();
      }
      return false;
    });
    return;
  }
  if (data->universal) {
    Match m;
    data->universal->apply(text, data->program.names.size(), m.small.data());
    if (!data->group_names.empty()) m.owner = data;
    emit(m);
    return;
  }
  if (data->one_pass && data->one_pass->anchored) {
    if (auto m = search(text, caps)) emit(m);
    return;
  }
  if (capture_count() < 9) {
    for (const auto& m : find_all(text)) emit(m);
    return;
  }
  auto self = *this;
  size_t pos = 0;
  while (pos <= text.size()) {
    auto m = self.run(text, detail::Mode::search, pos, &caps);
    if (!m) break;
    auto v = m.view();
    size_t end = text.empty() ? 0 : size_t(v.data() - text.data()) + v.size();
    emit(m);
    if (end == text.size() && v.empty()) break;
    pos = end + v.empty();
  }
}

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
    return Regex(pattern, backend);
  } catch (Error e) {
    return e;
  }
}

}  // namespace rexc

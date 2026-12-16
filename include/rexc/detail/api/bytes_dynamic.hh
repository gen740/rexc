#pragma once
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "../compiler/compiled.hh"
#include "../engine/frontier.hh"
#include "../scan/scan_cursor.hh"
#include "capture_slots.hh"
#include "range.hh"
#include "result.hh"

namespace rexc {

// Runtime compilation and matching
using JitStatus = detail::JitStatus;

namespace detail {

struct Diagnostics;

}

namespace unicode {

class Regex;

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

class Match : private detail::CaptureSlots {
  friend class Regex;
  friend struct detail::RangeCursor<Regex>;
  std::shared_ptr<const detail::Compiled> owner;
  const detail::Capture* borrowed = nullptr;
  // A short, wide one-pass result owns offsets instead of allocating
  // a vector of views. Copies stay valid when the iterator advances.
  std::optional<std::array<unsigned char, 2 * detail::Names::compact>> offsets;

  detail::Capture resolve(std::size_t i) const;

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
  JitStatus jit_status() const;

 private:
  friend class Match;
  friend struct detail::Diagnostics;
  std::size_t code_size() const;

  explicit Regex(std::shared_ptr<const detail::Compiled> plan)
      : data(std::move(plan)) {}
  friend struct detail::Range<Regex>;
  friend class unicode::Regex;

  // Capture-free UTF-8 lowering needs only a byte span, not a second
  // owning Match for every result in the outer iterator.
  detail::Capture span(detail::View text, std::size_t start) const {
    if (data->large && data->large->dictionary)
      return data->large->dictionary->run(text, detail::Mode::search, start);
    return dispatch<Output::span>(text, start, nullptr);
  }

  detail::Capture next_span(std::string_view text, std::size_t start,
                            detail::RangeCursor<Regex>& cursor) const;
  std::optional<std::size_t> bulk_count(std::string_view text) const;

  static Match singleton(detail::View hit) { return Match(hit); }

  detail::Range<Regex> short_range(std::string_view text) const;
  Match first(std::string_view text, detail::RangeCursor<Regex>& cursor) const;
  void advance(std::string_view text, std::size_t start, Match& current,
               detail::RangeCursor<Regex>& cursor) const;
  template <class R, class... Options>
  friend detail::CompileResult<R> detail::compile_pattern(std::string_view,
                                                          Options...);
  std::shared_ptr<const detail::Compiled> data;

  explicit Regex(std::string_view pattern)
      : data(std::make_shared<detail::Compiled>(pattern, true)) {}

  Regex(std::string_view pattern, detail::NoJit)
      : data(std::make_shared<detail::Compiled>(pattern, false)) {}

  detail::Capture fixed_search(detail::View s, detail::Mode mode,
                               size_t start) const;
  bool probe_general(detail::View text) const;
  enum class Output { span, captures };
  template <Output output>
  using ResultFor =
      std::conditional_t<output == Output::span, detail::Capture, Match>;
  template <Output output>
  auto dispatch(std::string_view text, std::size_t start, Captures* caps) const
      -> ResultFor<output>;
  Match run(std::string_view, detail::Mode, std::size_t,
            Captures* = nullptr) const;
};

[[nodiscard]] inline Result compile(std::string_view pattern) {
  return detail::compile_pattern<Regex>(pattern);
}

[[nodiscard]] inline Result compile(std::string_view pattern,
                                    detail::NoJit opt) {
  return detail::compile_pattern<Regex>(pattern, opt);
}

inline Match::operator bool() const { return whole().has_value(); }

inline std::string_view Match::view() const {
  return whole().value_or(std::string_view{});
}

inline detail::Capture Match::resolve(std::size_t i) const {
  return Regex(owner).match(view())[i];
}

[[gnu::always_inline]] inline detail::Capture Match::operator[](
    std::size_t i) const {
  if (single) return i ? alternative(i) : small[0];
  if (i && offsets) {
    if (i >= (*offsets)[0]) return {};
    auto begin = (*offsets)[2 * i], end = (*offsets)[2 * i + 1];
    if (begin > end || end == 255) return {};
    return std::string_view(small[0]->data() + begin, end - begin);
  }
  if (!owner) return i < small.size() && small[0] ? small[i] : std::nullopt;
  if (i >= owner->program.names.size()) return {};
  if (deferred && i) return resolve(i);
  return borrowed ? borrowed[i] : slot(i);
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

template <Regex::Output output>
inline auto Regex::dispatch(std::string_view text, std::size_t start,
                            Captures* caps) const -> ResultFor<output> {
  if (data->rejects(text, start) || start > text.size() ||
      text.size() - start < data->program.min_bytes)
    return {};
  if (!data->scan.general())
    return ResultFor<output>(data->scan_simple(text, start));
  if (data->window.length && data->group_names.empty()) {
    Match m;
    data->window.match(data->program, text, detail::Mode::search, start,
                       m.small.data(), data->native.get());
    if constexpr (output == Output::captures)
      return m;
    else
      return ResultFor<output>(m.small[0]);
  }
  if constexpr (output == Output::span)
    return run(text, detail::Mode::search, start, caps).whole();
  else
    return ResultFor<output>(run(text, detail::Mode::search, start, caps));
}

inline Match Regex::search(std::string_view text, std::size_t start) const {
  return dispatch<Output::captures>(text, start, nullptr);
}

inline detail::Capture Regex::next_span(
    std::string_view text, std::size_t start,
    detail::RangeCursor<Regex>& cursor) const {
  if (text.size() - start < data->program.min_bytes) return {};
  return cursor.scanner->next(data->program, text, start, cursor.window_end,
                              [&](detail::View window) -> detail::Capture {
                                return dispatch<Output::span>(window, 0,
                                                              nullptr);
                              });
}

inline std::optional<std::size_t> Regex::bulk_count(
    std::string_view text) const {
  if (text.size() < data->empty_after) return text.size() + 1;
  if (data->lines.set >= 0)
    return data->lines.count(text, [&](auto line) {
      return data->accepts_line(data->program, line);
    });
  if (data->scan.is(detail::Compiled::Scan::Class::byte_class))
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
  // Unambiguous anchored plans can produce at most one result.
  if (data->probe == detail::Compiled::Probe::one_pass ||
      data->probe == detail::Compiled::Probe::chain || data->universal)
    return contains(text);
  if (text.size() <= 256 && data->scan.general() && data->large &&
      !data->large->dictionary && data->program.min_bytes &&
      !data->program.straight && !data->engine.get<detail::TokenDfa>() &&
      data->program.code[data->program.entry].op != detail::Op::begin &&
      data->large->counter.reused()) {
    if (auto n = data->large->counter.count(
            data->program, text,
            [&](int id, int c) { return data->program.sets[id].has(c); }))
      return n;
  }
  // Bound repeated lookahead. An exhausted ordered search leaves no
  // partial total visible and the regular range takes over.
  if (text.size() <= 256 && data->probe == detail::Compiled::Probe::ordered) {
    auto ordered = data->engine.get<detail::OrderedScan>();
    size_t pos = 0, total = 0;
    while (text.size() - pos >= data->program.min_bytes) {
      detail::Capture span;
      if (!ordered->search<false, false>(data->program, text, pos, &span))
        return {};
      if (!span) break;
      ++total;
      pos = detail::match_end(text, *span);
    }
    return total;
  }
  // A bounded entry probe can count nonempty matches without allocating
  // tag banks. Restart with the ordinary iterator if the probe runs out.
  if (text.size() <= 256 && data->scan.general() && data->large &&
      data->large->entry && data->program.min_bytes &&
      data->program.names.size() > detail::inline_tags / 2) {
    size_t total = 0, pos = 0;
    while (pos < text.size()) {
      detail::Capture hit;
      if (!data->large->entry->probe<false>(data->program, text, pos, &hit))
        return {};
      if (!hit) break;
      ++total;
      pos = detail::match_end(text, *hit);
    }
    return total;
  }
  // Dictionary entries and simple kernels are nonempty. Iterate without
  // materializing slots or dispatching through the full match engine.
  auto count_spans = [&](auto next) {
    size_t total = 0, pos = 0;
    while (pos < text.size()) {
      auto hit = next(pos);
      if (!hit) break;
      pos = detail::match_end(text, *hit);
      ++total;
    }
    return total;
  };
  if (data->large && data->large->dictionary) {
    const auto& dict = *data->large->dictionary;
    return count_spans(
        [&](size_t pos) { return dict.run(text, detail::Mode::search, pos); });
  }
  // A greedy fallback must retain its resume offset between hits.
  if (text.size() <= 256 && !data->scan.general() && data->program.min_bytes &&
      data->edge.kind != detail::EdgeScan::fallback_run)
    return count_spans([&](size_t pos) { return data->scan_simple(text, pos); });
  // Bound repeated lookahead and keep windowed scanning on long inputs.
  if (text.size() <= 512 && data->scan.general())
    if (auto scanner = data->scanner())
      return scanner->count(data->program, text);
  return {};
}

inline Match Regex::first(std::string_view text,
                          detail::RangeCursor<Regex>& cursor) const {
  const auto& p = data->program;
  if (text.size() < data->empty_after) {
    cursor.empty_tail = text.size() + 1;
    return Match(text.substr(0, 0));
  }
  // find_all already checked the input bounds. These kernels never
  // capture, so initialize the whole span directly in the iterator.
  if (!data->scan.general()) return Match(data->scan_simple(text, 0));
  if (data->probe == detail::Compiled::Probe::window ||
      data->probe == detail::Compiled::Probe::end_run) {
    Match m;
    if (data->window.length)
      data->window.match(p, text, detail::Mode::search, 0, m.small.data(),
                         data->native.get());
    else
      data->sequence.end_run.match(p, text, true, 0, m.small.data());
    if (m.small[0] && !data->group_names.empty()) m.owner = data;
    return m;
  }
  if (data->universal) {
    Match m;
    data->universal->apply(text, p.names.size(), m.small.data());
    if (!data->group_names.empty()) m.owner = data;
    return m;
  }
  if (data->separator.exact)
    return Match(data->separator.locate<true>(text, 0, cursor.window_end));
  if (data->chain) {
    Match m;
    if (data->chain->match(text, p.names.size(), m.small.data()) &&
        !data->group_names.empty())
      m.owner = data;
    return m;
  }
  if (data->probe == detail::Compiled::Probe::one_pass) {
    Match m;
    const bool narrow = text.size() < 255 && p.names.size() > m.small.size();
    auto out = narrow ? m.small.data() : m.prepare(p.names.size());
    auto cuts = narrow ? m.offsets.emplace().data() : nullptr;
    if (data->one_pass->match(p, text, out, cuts)) {
      // Slot zero already lives in small. Store the group bound in its
      // spare byte so unnamed captures need no shared owner.
      if (narrow) cuts[0] = static_cast<unsigned char>(p.names.size());
      if (!m.large.empty() || !data->group_names.empty()) m.owner = data;
      return m;
    }
    if (!data->one_pass->speculative) return {};
  }
  if (data->large && data->large->entry && p.code.size() > 4096 && p.min_bytes &&
      text.size() >= 4096) {
    cursor.cache.filter =
        std::make_unique<detail::Frontier>(p, *data->large->entry);
    auto pos = cursor.cache.filter->candidate(text, 0);
    if (pos == detail::View::npos) return {};
    return search(text, pos);
  }
  cursor.scanner = data->scanner();
  if (cursor.scanner) {
    Match m(next_span(text, 0, cursor));
    if (m && p.names.size() > 1) {
      m.owner = data;
      m.deferred = true;
    }
    return m;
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
  if (data->scan.general()) {
    // A successful token transition already identifies the only
    // participating group. Keep fallback matches on the normal path.
    if (auto tokens = data->engine.get<detail::TokenDfa>()) {
      if (!current.single || !tokens->search(data->program, text, start,
                                             current.small[0], current.single))
        current = search(text, start);
      return;
    }
    if (data->chain || data->anchored_width || data->universal ||
        data->probe == detail::Compiled::Probe::one_pass ||
        (start == text.size() && data->program.min_bytes)) {
      if (current.large.empty())
        current.small[0].reset();
      else
        current.large[0].reset();
      return;
    }
    if (data->large && data->large->dictionary) {
      current.small[0] =
          data->large->dictionary->run(text, detail::Mode::search, start);
      return;
    }
    if (data->word_choices && current.single) {
      current.small[0] = data->word_choices->next(text, start, current.single);
      return;
    }
    if (data->separator.exact) {
      current.small[0] =
          data->separator.locate<true>(text, start, cursor.window_end);
      return;
    }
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
    current = search(text, start);
  } else if (start >= text.size())
    current.small[0].reset();
#if defined(REXC_DETAIL_AVX2)
  else if (data->scan.is(detail::Compiled::Scan::Class::run) &&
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
  } else if (data->scan.paired())
    current.small[0] = data->paired(text, start, cursor);
#endif
  else if (data->scan.is(detail::Compiled::Scan::Direct::edge) &&
           data->edge.kind == detail::EdgeScan::fallback_run)
    current.small[0] =
        data->edge.greedy(data->program, text, start, cursor.resume);
  else if (data->scan.is(detail::Compiled::Scan::Anchored::ending))
    current.small[0] =
        data->suffix.ending(data->program, text, start, cursor, data->classes);
  else if (data->scan.triple()) {
    auto hit = data->scan.is(detail::Compiled::Scan::Literal::folded_triple)
                   ? cursor.next<true>(text, start, data->literal)
                   : cursor.next(text, start, data->literal);
    if (hit == detail::View::npos)
      current.small[0].reset();
    else
      current.small[0] = text.substr(hit, 3);
  } else
    current.small[0] = data->scan_simple(text, start);
}

[[gnu::always_inline]] inline detail::Range<Regex> Regex::find_all(
    std::string_view text) const {
  if (data->rejects(text, 0) || text.size() < data->program.min_bytes ||
      (data->final_range.hi >= 0 &&
       detail::next_in(text, 0, data->final_range) == detail::View::npos))
    return {};
  // Each expression has one entry check, selected at compile time.
  using Start = detail::Compiled::RangeStart;
  switch (data->range_start) {
    case Start::normal:
      break;
    case Start::fixed_boundary: {
      // An anchored fixed-width chain can test the final assertion
      // before walking its fields or materializing any capture slots.
      const auto end = data->program.min_bytes;
      if (detail::word(static_cast<unsigned char>(text[end - 1])) ==
          (end < text.size() &&
           detail::word(static_cast<unsigned char>(text[end]))))
        return {};
      break;
    }
    case Start::dictionary: {
      const auto& dict = *data->large->dictionary;
      if (text.size() < dict.min_width()) return {};
      if (text.size() / 2 >= dict.min_width()) break;
      auto hit = dict.run(text, detail::Mode::search, 0);
      return hit ? detail::Range<Regex>(*hit) : detail::Range<Regex>();
    }
    case Start::short_pair:
    case Start::short_literal:
    case Start::short_class:
      if (text.size() <= 96) return short_range(text);
      break;
    case Start::required:
      if (text.size() > data->program.min_bytes &&
          !data->prefilter.required.possible(text, 0))
        return {};
      break;
    case Start::branch:
      if (data->engine.get<detail::BranchFilter>()->candidate(
              data->program, text) == detail::View::npos)
        return {};
      break;
    case Start::compact:
      if (text.size() != data->program.length) break;
      [[fallthrough]];
    case Start::whole:
      if (text.empty()) break;
      return test(text) ? detail::Range<Regex>(text) : detail::Range<Regex>();
    case Start::fixed: {
      const auto& fixed = data->direct;
      if (text.size() < fixed.length ||
          (fixed.begin && fixed.end && text.size() != fixed.length))
        return {};
      auto hit = text.substr(fixed.begin ? 0 : text.size() - fixed.length,
                             fixed.length);
      auto fn = data->native.get();
      if (fn ? fn(hit.data(), hit.size()) : fixed.test(hit))
        return detail::Range<Regex>(hit);
      return {};
    }
  }
  return {*this, text};
}

// Prove a singleton before retaining the regex. Keep the two scans out
// of the general iterator setup and bound duplicate work on dense inputs.
[[gnu::noinline]] inline detail::Range<Regex> Regex::short_range(
    detail::View text) const {
  using Start = detail::Compiled::RangeStart;
  if (data->range_start == Start::short_pair) {
    auto scan = [&](detail::View s) {
      return data->fixed_pair->search(data->program, data->classes, s);
    };
    auto hit = scan(text);
    if (!hit) return {};
    auto end = detail::match_end(text, *hit);
    if (end == text.size() || !scan(text.substr(end)))
      return detail::Range<Regex>(*hit);
  } else if (data->range_start == Start::short_literal) {
    auto hit = data->literal_search(text, 0);
    if (!hit) return {};
    auto end = detail::match_end(text, *hit);
    if (text.size() - end < hit->size() || !data->literal_search(text, end))
      return detail::Range<Regex>(*hit);
  } else {
    auto pos = data->run.locate(data->program, text, 0);
    if (pos == detail::View::npos) return {};
    if (pos + 1 == text.size() ||
        data->run.locate(data->program, text, pos + 1) == detail::View::npos)
      return detail::Range<Regex>(text.substr(pos, 1));
  }
  return {*this, text};
}

inline detail::Capture Regex::fixed_search(detail::View s, detail::Mode mode,
                                           size_t start) const {
  auto& plan = data->direct;
  auto length = data->program.length;
  if (s.size() < length) return {};
  auto last = mode == detail::Mode::search && (!plan.active || !plan.begin)
                  ? s.size() - length
                  : 0;
  // Direct and verified fixed-width plans are eager. Select the verifier
  // once, outside the candidate loop, without re-entering test().
  auto fn = data->native.get();
  if (plan.active && plan.end) start = std::max(start, s.size() - length);
  for (; start <= last; ++start) {
    start = data->filter.next(s, start, last);
    if (start == std::string_view::npos) break;
    auto candidate = s.substr(start, length);
    if (fn ? !fn(candidate.data(), length) : !plan.test(candidate)) continue;
    return candidate;
  }

  return {};
}

// The uncommon fallback never constructs Match or saves capture registers.
inline bool Regex::probe_general(detail::View text) const {
  const auto& p = data->program;
  if (data->universal || text.size() < data->empty_after) return true;
  if (auto scanner = data->scanner())
    if (auto found = scanner->contains(p, text)) return *found;
  detail::Capture hit;
  std::vector<size_t> scratch;
  detail::LargePlan::threads<false>(p, text, detail::Mode::search, 0, &hit,
                                    scratch, detail::LargePlan::Bytes{p});
  return bool(hit);
}

inline bool Regex::contains(std::string_view text) const {
  using Probe = detail::Compiled::Probe;
  const auto& p = data->program;
  if (data->rejects(text, 0) || text.size() < p.min_bytes) return false;
  switch (data->probe) {
    case Probe::simple:
      if (data->edge.kind == detail::EdgeScan::word_run)
        return detail::WordRuns::each(text, data->edge.length,
                                      [](size_t, size_t) { return true; });
      return bool(data->scan_simple(text, 0));
    case Probe::separator:
      return data->separator.contains(p, text);
    case Probe::whole:
      return test(text);
    case Probe::lines:
      if (data->any_line_byte && !data->lines.minimum) return true;
      return bool(data->lines.search(
          text, 0, [&](auto line) { return data->accepts_line(p, line); }));
    case Probe::end_run: {
      detail::Capture hit[2];
      data->sequence.end_run.match(p, text, true, 0, hit);
      return bool(hit[0]);
    }
    case Probe::window: {
      detail::Capture hit[detail::inline_tags / 2];
      data->window.match(p, text, detail::Mode::search, 0, hit,
                         data->native.get());
      return bool(hit[0]);
    }
    case Probe::direct: {
      if (!data->direct.length && !data->direct.run)
        return !(data->direct.begin && data->direct.end) || text.empty();
      if (!data->direct.run)
        return bool(fixed_search(text, detail::Mode::search, 0));
      detail::Capture hit;
      detail::scan_class(data->direct.ranges[0], data->direct.length, text,
                         detail::Mode::search, 0, &hit);
      return bool(hit);
    }
    case Probe::dictionary:
      return bool(data->large->dictionary->run(text, detail::Mode::search, 0));
    case Probe::literal: {
      detail::Capture hit;
      std::vector<size_t> scratch;
      data->large->run(p, text, detail::Mode::search, 0, &hit, scratch);
      return bool(hit);
    }
    case Probe::branch: {
      auto branches = data->engine.get<detail::BranchFilter>();
      auto start = branches->candidate(p, text);
      if (start == detail::View::npos) return false;
      detail::Capture hit;
      branches->search<false>(p, text, start, &hit);
      return bool(hit);
    }
    case Probe::ordered: {
      auto start = data->prefilter.next_candidate(text, 0);
      if (start == detail::View::npos) return false;
      detail::Capture hit;
      if (data->engine.get<detail::OrderedScan>()->search<false, false>(
              p, text, start, &hit))
        return bool(hit);
      break;
    }
    case Probe::chain:
      return data->chain->match(text, 0, nullptr);
    case Probe::one_pass:
      if (data->one_pass->match<false>(p, text, nullptr)) return true;
      if (!data->one_pass->speculative) return false;
      break;
    case Probe::general:
      break;
  }
  return probe_general(text);
}

inline bool Regex::operator()(std::string_view text) const { return test(text); }

inline Match Regex::search(std::string_view s, Captures& caps) const {
  return dispatch<Output::captures>(s, 0, &caps);
}

inline std::size_t Regex::capture_count() const {
  return data->program.names.captures();
}

inline std::size_t Regex::code_size() const {
  return data->native_size() + (data->hot ? data->hot->bytes.load() : 0) +
         (data->one_pass && data->one_pass->native
              ? data->one_pass->native->k.code.size()
              : 0) +
         (data->tagged ? data->tagged->k.code.size() : 0);
}

inline JitStatus Regex::jit_status() const {
  const auto& verifier = data->verifier();
  return code_size() ? JitStatus::ready : verifier.status();
}

inline bool Regex::test(std::string_view s) const {
  if (data->run_max) return bool(data->counted(s, detail::Mode::full, 0));
  if (detail::ClassRun::simd && data->run.head >= 0 && s.size() >= 9)
    return data->run.test(data->program, s);
  if (auto fn = data->verifier().get()) {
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
    if (m.small[0] && !data->group_names.empty()) m.owner = data;
    return m;
  }
  if (data->window.length) {
    data->window.match(p, s, mode, start, m.small.data(), data->native.get());
    if (m.small[0] && !data->group_names.empty()) m.owner = data;
    return m;
  }
  auto n = p.names.size();
  if (start > s.size() || s.size() - start < p.min_bytes) return m;
  if (mode == detail::Mode::search) {
    if (data->empty_after && s.size() - start < data->empty_after)
      return Match(s.substr(start, 0));
    if (data->chain) {
      if (!start && data->chain->match(s, n, m.small.data()) &&
          !data->group_names.empty())
        m.owner = data;
      return m;
    }
    if (data->word_choices &&
        (!start || !detail::word(static_cast<unsigned char>(s[start - 1])))) {
      m.small[0] = data->word_choices->next(s, start, m.single);
      if (m.small[0] && !data->group_names.empty()) m.owner = data;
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
    auto out = m.prepare(n, caps ? &caps->values : nullptr);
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
  if (mode == detail::Mode::search && data->lines.set >= 0)
    return Match(data->lines.search(
        s, start, [&](auto line) { return data->accepts_line(p, line); }));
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
    if (!start) start = branches->candidate(p, s);
    if (start == detail::View::npos) return m;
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
  if (data->large || n > m.small.size()) {
    std::vector<std::size_t> local;
    auto& scratch = caps ? caps->scratch : local;
    auto out = m.prepare(n, caps ? &caps->values : nullptr);
    if (data->large) {
      data->large->run(p, s, mode, start, out, scratch);
    } else {
      scratch.resize(4 * p.code.size() * n);
      detail::execute<true>(p, s, mode, start, scratch.data(), out);
    }
    if (caps && n > m.small.size()) m.borrowed = out;
    return m;
  }
  auto fixed_match = [&](std::string_view hit) {
    m.small[0] = hit;
    for (size_t i = 1; i < n; ++i) {
      auto pos = data->offsets[2 * i];
      if (pos != std::string_view::npos)
        m.small[i] = hit.substr(pos, data->offsets[2 * i + 1] - pos);
    }
  };
  if (mode == detail::Mode::full && (n == 1 || p.straight)) {
    if (test(s)) fixed_match(s);
  } else if (data->direct.run) {
    detail::scan_class(data->direct.ranges[0], data->direct.length, s, mode,
                       start, m.small.data());
  } else if (data->direct.active || data->verify_fixed) {
    if (auto hit = fixed_search(s, mode, start)) fixed_match(*hit);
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
  } else if (p.straight) {
    detail::straight_match(p, s, mode, start, m.small.data(), data->filter);
  } else {
    if (data->sequence.match(p, s, mode == detail::Mode::search,
                             mode == detail::Mode::full, start, m.small.data(),
                             [&](auto& c) { return c.interpret(p); }))
      return m;
    data->simulate(s, mode, start, m.small.data(),
                   caps ? &caps->scratch : nullptr);
  }
  return m;
}

}  // namespace bytes
}  // namespace rexc

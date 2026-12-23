#pragma once
#include "../base/storage.hh"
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
  // A frontier holds pointers into its own state index. A copied iterator
  // continues with the regular ordered matcher.
  struct Cache {
    base::Box<detail::Frontier> filter;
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
  detail::InnerLiteral::Cursor window;
  // A resolved singleton, or an empty match at every remaining offset.
  // Includes the current match and the terminal match at EOF.
  size_t remaining = 0;
  bool drain(base::Option<bytes::Match>& current);
  base::Vec<size_t> scratch;
};

namespace bytes {

// Scratch space for large matches. Consume each match before reusing this
// object.
class Captures {
  friend class Regex;
  base::Vec<size_t> scratch;
  base::Vec<detail::Capture> values;
};

class Match : private detail::CaptureSlots {
  friend class Regex;
  friend struct detail::RangeCursor<Regex>;
  base::Shared<detail::Compiled> owner;
  const detail::Capture* borrowed = nullptr;
  // A short, wide one-pass result owns offsets instead of allocating
  // a vector of views. Copies stay valid when the iterator advances.
  base::Option<base::Array<unsigned char, 2 * detail::Names::compact>> offsets;

  detail::Capture resolve(size_t i) const;
  // Keep deferred and borrowed storage out of the inner loop when
  // callers inspect every capture of a single winning alternative.
  bool owned(size_t i, rexc::View& value) const;

  explicit Match(detail::Capture hit) { small[0] = hit; }

  const detail::Capture& whole() const {
    if (borrowed) return borrowed[0];
    return large.empty() ? small[0] : large[0];
  }

 public:
  Match() = default;
  explicit operator bool() const;
  rexc::View view() const;
  detail::Capture operator[](size_t i) const;
  detail::Capture operator[](rexc::View name) const;
};

}  // namespace bytes

// The last match needs no engine dispatch. Counts above one only occur
// when the preferred branch can no longer fit and the empty arm wins.
[[gnu::always_inline]] inline bool detail::RangeCursor<bytes::Regex>::drain(
    base::Option<bytes::Match>& current) {
  if (!remaining) return false;
  if (--remaining)
    current->small[0] = View(current->small[0]->data() + 1, 0);
  else
    current.reset();
  return true;
}

namespace bytes {

class Regex : public detail::BufferInput<Regex> {
 public:
  using detail::BufferInput<Regex>::match;
  using detail::BufferInput<Regex>::prefix;
  using detail::BufferInput<Regex>::search;
  using detail::BufferInput<Regex>::test;
  using detail::BufferInput<Regex>::contains;
  using detail::BufferInput<Regex>::operator();
  using detail::BufferInput<Regex>::find_all;

  template <detail::CString P>
  Match search(P text, Captures& caps) const {
    return text != nullptr ? search(rexc::View{text}, caps) : Match{};
  }

  Match match(rexc::View text) const;
  Match prefix(rexc::View text) const;
  Match search(rexc::View text, Captures& caps) const;
  Match search(rexc::View text, size_t start = 0) const;
  detail::Range<Regex> find_all(rexc::View text) const;
  bool contains(rexc::View text) const;
  bool test(rexc::View text) const;
  bool operator()(rexc::View text) const;

  size_t capture_count() const;
  JitStatus jit_status() const;

 private:
  friend class Match;
  friend struct detail::Diagnostics;
  size_t code_size() const;

  explicit Regex(base::Shared<detail::Compiled> plan) : data(base::move(plan)) {}
  friend struct detail::Range<Regex>;
  friend class unicode::Regex;

  // Capture-free UTF-8 lowering needs only a byte span, not a second
  // owning Match for every result in the outer iterator.
  detail::Capture span(detail::View text, size_t start) const {
    if (data->large && data->large->dictionary)
      return data->large->dictionary->run(text, detail::Mode::search, start);
    return dispatch<Output::span>(text, start, nullptr);
  }

  detail::Capture next_span(rexc::View text, size_t start,
                            detail::RangeCursor<Regex>& cursor) const;
  base::Option<size_t> bulk_count(rexc::View text) const;

  static Match singleton(detail::View hit) { return Match(hit); }

  detail::Range<Regex> start_range(rexc::View text) const;
  detail::Range<Regex> short_range(rexc::View text) const;
  Match first(rexc::View text, detail::RangeCursor<Regex>& cursor) const;
  void advance(rexc::View text, size_t start, Match& current,
               detail::RangeCursor<Regex>& cursor) const;
  void advance_match(rexc::View text, size_t start, Match& current,
                     detail::RangeCursor<Regex>& cursor) const;
  template <class R, class... Options>
  friend detail::CompileResult<R> detail::compile_pattern(rexc::View,
                                                          Options...);
  base::Shared<detail::Compiled> data;

  explicit Regex(rexc::View pattern, Error* error)
      : data(base::Shared<detail::Compiled>::make(pattern, true, error)) {}

  Regex(rexc::View pattern, Error* error, detail::NoJit)
      : data(base::Shared<detail::Compiled>::make(pattern, false, error)) {}

  detail::Capture fixed_search(detail::View s, detail::Mode mode,
                               size_t start) const;
  bool probe_general(detail::View text) const;
  Match window_match(detail::View text, detail::Mode mode, size_t start) const;
  Match chain_match(detail::View text, bool full = false) const;
  enum class Output { span, captures };
  template <Output output>
  using ResultFor =
      base::conditional_t<output == Output::span, detail::Capture, Match>;
  template <Output output, class Trace = detail::IgnoreRoute>
  auto dispatch(rexc::View text, size_t start, Captures* caps,
                Trace trace = {}) const -> ResultFor<output>;
  template <detail::Mode entry, class Trace = detail::IgnoreRoute>
  Match run(rexc::View, size_t start = 0, Captures* = nullptr,
            Trace trace = {}) const;
};

[[nodiscard]] inline Result compile(rexc::View pattern) {
  return detail::compile_pattern<Regex>(pattern);
}

[[nodiscard]] inline Result compile(rexc::View pattern, detail::NoJit opt) {
  return detail::compile_pattern<Regex>(pattern, opt);
}

template <detail::CString P, class... Opt>
  requires(sizeof...(Opt) == 0 ||
           (sizeof...(Opt) == 1 && (__is_same(Opt, detail::NoJit) && ...)))
[[nodiscard]] inline Result compile(P pattern, Opt... opt) {
  if (pattern == nullptr) return Result{Error{0, "null pattern"}};
  return detail::compile_pattern<Regex>(View{pattern}, opt...);
}

[[nodiscard]] inline Result compile(const char* pattern, size_t size) {
  if (pattern == nullptr) return Result{Error{0, "null pattern"}};
  return detail::compile_pattern<Regex>(View{pattern, size});
}

[[nodiscard]] inline Result compile(const char* pattern, size_t size,
                                    detail::NoJit opt) {
  if (pattern == nullptr) return Result{Error{0, "null pattern"}};
  return detail::compile_pattern<Regex>(View{pattern, size}, opt);
}

inline Match::operator bool() const { return whole().has_value(); }

inline rexc::View Match::view() const { return whole().value(); }

inline detail::Capture Match::resolve(size_t i) const {
  return Regex(owner).match(view())[i];
}

[[gnu::always_inline]] inline detail::Capture Match::operator[](size_t i) const {
  if (single) return alternative(i);
  if (i && offsets) {
    if (i >= (*offsets)[0]) return {};
    auto begin = (*offsets)[2 * i], end = (*offsets)[2 * i + 1];
    if (begin > end || end == 255) return {};
    return rexc::View(small[0]->data() + begin, end - begin);
  }
  if (!owner) return i < small.size() && small[0] ? small[i] : detail::Capture{};
  // Keep the view local so an inlined has_value() can discard it on the
  // common single-group path.
  rexc::View value;
  if (owned(i, value)) return value;
  return {};
}

[[gnu::noinline]] inline bool Match::owned(size_t i, rexc::View& value) const {
  if (i >= owner->program.names.size()) return false;
  const auto hit = deferred && i ? resolve(i) : borrowed ? borrowed[i] : slot(i);
  if (!hit) return false;
  value = *hit;
  return true;
}

inline detail::Capture Match::operator[](rexc::View name) const {
  if (!owner) return {};
  return (*this)[detail::lookup(owner->group_names, owner->program.names, name)];
}

inline Match Regex::match(rexc::View text) const {
  if (data->chain) return chain_match(text, true);
  return run<detail::Mode::full>(text);
}

inline Match Regex::prefix(rexc::View text) const {
  if (data->chain) return chain_match(text);
  return run<detail::Mode::prefix>(text);
}

template <Regex::Output output, class Trace>
inline auto Regex::dispatch(rexc::View text, size_t start, Captures* caps,
                            Trace trace) const -> ResultFor<output> {
  if (data->rejects(text, start) || start > text.size() ||
      text.size() - start < data->program.min_bytes) {
    trace("reject bounds");
    return {};
  }
  if (data->scan != detail::ScanKind::general) {
    trace(data->scan);
    return ResultFor<output>(data->scan_simple(text, start));
  }
  if (data->routes.guard_heads() &&
      data->routes.probe == detail::EntryPlan::Probe::ordered &&
      data->program.code[data->program.entry].op == detail::Op::boundary) {
    const auto& heads = data->witness_plan().heads;
    const auto& p = data->program;
    if (heads.pairs.gap && heads.leading < 0 &&
        p.names.size() <= detail::inline_slots) {
      trace("ordered head pairs");
      auto ordered = data->engine.get<detail::OrderedScan>();
      Match m;
      if (ordered->search<false>(p, text, start, m.small.data(), [&](size_t i) {
            return heads.next(p, text, i);
          })) {
        if constexpr (output == Output::span)
          return m.whole();
        else {
          if (m.small[0] && !data->group_names.empty()) m.owner = data;
          return m;
        }
      }
    }
  }
  using Policy = detail::SearchPolicy;
  const auto filter = Policy::filter(data->routes.filter, text.size(), start);
  if (filter == Policy::FilterStep::heads) {
    trace("head guard");
    start = data->guard(text, start);
    if (start == detail::View::npos) return {};
  }
  if (data->tagged && data->program.names.size() == 1 &&
      data->sequence.candidate.byte >= 0) {
    detail::Capture hit;
    trace("tagged JIT");
    auto budget = text.size() - start;
    if (data->tagged_match(text, detail::Mode::search, start, &hit, budget))
      return ResultFor<output>(hit);
  }
  if (filter == Policy::FilterStep::witness && !start) {
    const auto& plan = data->witness_plan();
    trace("byte witness");
    start = plan.candidate(data->program, text, false);
    if (start == detail::View::npos) return {};
    // The rewind can give the exact start of a bounded field. Try the
    // existing deterministic prefix walker once before creating threads.
    // A failed guess leaves every later start available to the matcher.
    if (data->sequence.valid && data->sequence.grouped && !data->tagged &&
        data->program.names.size() == 1) {
      detail::Capture hit;
      const auto& p = data->program;
      trace("prefix trial");
      if (data->sequence.match(p, text, false, false, start, &hit,
                               [&](auto& c) { return c.interpret(p); }) &&
          hit)
        return ResultFor<output>(hit);
    }
    if (Policy::use_span_rows(detail::Planner::witness_facts(*data, plan),
                              text.size() - start)) {
      detail::Capture hit;
      trace("span rows");
      if (data->capture_rows.run(data->program, text, detail::Mode::search,
                                 start, &hit))
        return ResultFor<output>(hit);
    }
  }
  if (data->window) {
    trace("window");
    if constexpr (output == Output::captures)
      return window_match(text, detail::Mode::search, start);
    else
      return window_match(text, detail::Mode::search, start).whole();
  }
  if constexpr (output == Output::span)
    return run<detail::Mode::search>(text, start, caps, trace).whole();
  else
    return run<detail::Mode::search>(text, start, caps, trace);
}

inline Match Regex::search(rexc::View text, size_t start) const {
  return dispatch<Output::captures>(text, start, nullptr);
}

inline detail::Capture Regex::next_span(
    rexc::View text, size_t start, detail::RangeCursor<Regex>& cursor) const {
  if (text.size() - start < data->program.min_bytes) return {};
  return cursor.scanner->next(data->program, text, start, cursor.window,
                              [&](detail::View window) -> detail::Capture {
                                return dispatch<Output::span>(window, 0,
                                                              nullptr);
                              });
}

inline base::Option<size_t> Regex::bulk_count(rexc::View text) const {
  using Probe = detail::EntryPlan::Probe;
  if (data->scan == detail::ScanKind::run) {
    const auto& set = data->program.sets[data->program.run_set];
    if (data->program.minimum > 32)
      return detail::count_wide_runs(text, set, data->program.minimum);
    if (data->program.minimum > 1)
      return detail::count_long_runs(text, set, data->program.minimum);
    return detail::count_runs(text, set, set);
  }
  if (text.size() < data->empty_after) return text.size() + 1;
  // Unambiguous anchored plans can produce at most one result.
  if (data->routes.probe == Probe::one_pass ||
      data->routes.probe == Probe::chain || data->universal)
    return contains(text);
  const auto minimum = data->program.min_bytes;
  const bool short_input = text.size() <= 256;
  if (data->lines.set >= 0)
    return data->lines.count(text, [&](auto line) {
      return data->accepts_line(data->program, line);
    });
  // At most one match fits. A forward acceptance proves the count,
  // without recovering a greedy endpoint or building reverse rows.
  if (minimum > text.size() / 2) {
    if (text.size() == minimum && data->routes.probe == Probe::branch) {
      auto branches = data->engine.get<detail::BranchFilter>();
      if (branches->run_length) return branches->fits(text);
    }
    if (auto keywords = data->engine.get<detail::Keywords>())
      return keywords->contains(text, [](size_t) { return true; });
    if (data->routes.probe == Probe::general && data->large) {
      if (auto scanner = data->scanner()) {
        if (text.size() == minimum)
          if (auto found = scanner->minimum_match(data->program, text))
            return *found;
        if (auto found = scanner->contains(data->program, text)) return *found;
      }
    }
  }
  if (data->delimited && data->delimited->excluded >= 0)
    if (auto n = data->delimited->count_marked_runs(text)) return n;
  if (short_input && minimum)
    if (auto tokens = data->engine.get<detail::TokenDfa>()) {
      return detail::count_nonempty(
          text, minimum, [&](size_t pos, detail::Capture& hit) {
            size_t group;
            return tokens->search(data->program, text, pos, hit, group);
          });
    }
  if (data->scan == detail::ScanKind::optional_run) {
    const auto& run = data->optional_run;
    return run.count(text, data->program.sets[run.set]);
  }
  if (data->scan == detail::ScanKind::ending && data->suffix->head < 0)
    return data->suffix->count_runs(text,
                                    data->program.sets[data->suffix->body]);
  if (data->scan == detail::ScanKind::fixed_tail)
    return detail::count_fixed(text, data->program.length, [&](size_t pos) {
      return data->scan_fixed_tail(text, pos);
    });
  if (data->sparse.ascii >= 0 && data->sparse.middle >= 0)
    return detail::count_fixed(text, data->program.length, [&](size_t pos) {
      return data->sparse.search(data->program, text.substr(pos));
    });
  if (data->scan == detail::ScanKind::byte_class)
    return detail::count_bytes(text, data->program.sets[data->run.tail]);
  const auto& direct = data->direct;
  if (direct.active && direct.length == 1 && !direct.begin && !direct.end) {
    detail::Bits set;
    set.range(direct.ranges[0].lo, direct.ranges[0].hi);
    if (direct.run) return detail::count_runs(text, set, set);
    return detail::count_bytes(text, set);
  }
  if (data->run.head >= 0 && !data->program.straight)
    return detail::count_runs(text, data->program.sets[data->run.head],
                              data->program.sets[data->run.tail]);
  if (data->routes.probe == Probe::direct && !direct.run && data->program.length)
    return detail::count_spans(text, data->program.length, [&](size_t pos) {
      return fixed_search(text, detail::Mode::search, pos);
    });
  const auto& field = data->sequence.separated;
  if (field.right)
    return detail::count_nonempty(
        text, minimum, [&](size_t pos, detail::Capture& hit) {
          auto span = field.search(data->program, text, pos);
          if (!span.empty()) hit = span;
          return true;
        });
  if (data->separator.exact) {
    size_t stop = 0;
    return detail::count_spans(text, minimum, [&](size_t pos) {
      return data->separator.locate<true>(data->program, text, pos, stop);
    });
  }
  // The substring verifier of a tagged plan can be fast yet inspect
  // almost every byte as a candidate. Without a selective leading
  // literal count on the untagged automaton instead. Compact searches
  // that normally recover the span in reverse also need only endpoints.
  if (!short_input && data->untagged_count()) {
    const auto& plan = data->witness_plan();
    auto start = plan.candidate(data->program, text, false);
    if (start == detail::View::npos) return 0;
    if (auto n = data->count_rows<detail::CountDfa::Query::count>(text, start))
      return n;
  }
  if (data->tagged && minimum) {
    // Charge failed lookahead against the whole batch. On exhaustion
    // discard partial totals and use the regular iterator.
    auto budget = text.size();
    return detail::count_nonempty(
        text, minimum, [&](size_t pos, detail::Capture& hit) {
          return data->tagged_match<false>(text, detail::Mode::search, pos, &hit,
                                           budget);
        });
  }
  if (data->scan == detail::ScanKind::choices)
    return detail::count_nonempty(
        text, minimum, [&](size_t pos, detail::Capture& hit) {
          auto span = data->alternatives().search(text, pos);
          if (!span.empty()) hit = span;
          return true;
        });
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
  if (text.size() >= 256 &&
      ((direct.active && data->scan != detail::ScanKind::general) ||
       data->scan == detail::ScanKind::folded_triple)) {
    auto folded = data->scan == detail::ScanKind::folded_triple;
    return data->literal.dense_count(text, folded ? 3 : direct.length, folded);
  }
#endif
  if (data->edge && (data->edge->kind == detail::EdgeScan::word_run ||
                     data->edge->kind == detail::EdgeScan::word_class)) {
    size_t n = 0;
    auto visit = [&](size_t, size_t) {
      ++n;
      return false;
    };
    if (data->edge->kind == detail::EdgeScan::word_run)
      detail::WordRuns::each(text, data->edge->length, visit);
    else
      data->edge->each_word(data->program, text, visit);
    return n;
  }
  // A split after a shared literal can produce dense runs of matches.
  // Keep the prefix seek for sparse inputs, then count without captures.
  const auto* prefix = data->prefilter.prefix.get();
  if (!short_input &&
      (data->routes.use_witness() || (prefix && prefix->lookahead)) &&
      (data->routes.probe == Probe::general ||
       data->routes.probe == Probe::ordered) &&
      !data->sequence.valid) {
    auto start = data->candidate(text, false);
    if (start == detail::View::npos) return 0;
    // A long first gap favors the candidate scanner when the leading
    // run can be recovered from a mandatory interior byte. A dense
    // sequence of separators still benefits from shared count rows.
    const auto& marker = data->sequence.candidate;
    if (marker.first >= 0 && marker.byte >= 0 && start >= 512) return {};
    if (auto n = data->count_rows<detail::CountDfa::Query::count>(text, start))
      return n;
  }
  if (short_input && data->scan == detail::ScanKind::general && data->large &&
      !data->large->dictionary && minimum && !data->program.straight &&
      !data->engine.get<detail::TokenDfa>() &&
      data->program.code[data->program.entry].op != detail::Op::begin &&
      data->large->counter.reused()) {
    if (auto n = data->large->counter.count(
            data->program, text, detail::CountDfa::byte_sets(data->program)))
      return n;
  }
  // Bound repeated lookahead. An exhausted ordered search leaves no
  // partial total visible and the regular range takes over.
  if (short_input && data->routes.probe == Probe::ordered) {
    auto ordered = data->engine.get<detail::OrderedScan>();
    return detail::count_nonempty(
        text, minimum, [&](size_t pos, detail::Capture& hit) {
          return ordered->search<false, false>(data->program, text, pos, &hit);
        });
  }
  // A bounded entry probe can count nonempty matches without allocating
  // tag banks. Restart with the ordinary iterator if the probe runs out.
  if (short_input && data->scan == detail::ScanKind::general && data->large &&
      data->large->entry && minimum &&
      data->program.names.size() > detail::inline_slots) {
    return detail::count_nonempty(text, minimum,
                                  [&](size_t pos, detail::Capture& hit) {
                                    return data->large->entry->probe<false>(
                                        data->program, text, pos, &hit);
                                  });
  }
  if (data->large && data->large->dictionary) {
    const auto& dict = *data->large->dictionary;
    return detail::count_spans(text, dict.min_width(), [&](size_t pos) {
      return dict.run(text, detail::Mode::search, pos);
    });
  }
  // A failed greedy branch may already have scanned to the end of the
  // run. Keep its proof across hits, just as the range cursor does.
  if (data->edge && data->edge->kind == detail::EdgeScan::fallback_run) {
    const auto& edge = *data->edge;
    size_t resume = 0;
    if (edge.stop >= 0 && data->program.sets[edge.tail].has(edge.stop))
      return edge.count_segments(data->program, text);
    return detail::count_spans(text, 1, [&](size_t pos) {
      return edge.greedy(data->program, text, pos, resume);
    });
  }
  if (short_input && data->scan != detail::ScanKind::general && minimum)
    return detail::count_spans(
        text, minimum, [&](size_t pos) { return data->scan_simple(text, pos); });
  // Bound repeated lookahead and keep windowed scanning on long inputs.
  if (text.size() <= 512 && data->scan == detail::ScanKind::general)
    if (auto scanner = data->scanner())
      return scanner->count(data->program, text);
  return {};
}

inline Match Regex::first(rexc::View text,
                          detail::RangeCursor<Regex>& cursor) const {
  const auto& p = data->program;
  if (data->chain) {
    cursor.remaining = 1;
    return chain_match(text);
  }
  if (text.size() < data->empty_after) {
    cursor.remaining = text.size() + 1;
    return Match(text.substr(0, 0));
  }
  // find_all already checked the input bounds. These kernels never
  // capture, so initialize the whole span directly in the iterator.
  if (data->scan != detail::ScanKind::general)
    return Match(data->scan_simple<false>(text, 0, cursor));
  if (auto keywords = data->engine.get<detail::Keywords>()) {
    Match m;
    m.small[0] =
        keywords->next(text, 0, m.single, cursor, [](size_t) { return true; });
    if (p.names.size() > 1) m.owner = data;
    return m;
  }
  if (data->routes.probe == detail::EntryPlan::Probe::window ||
      data->routes.probe == detail::EntryPlan::Probe::end_run) {
    // These nonempty windows have no successor when either endpoint
    // is fixed by an absolute anchor.
    if ((data->window && data->window->anchored) ||
        data->sequence.end_run.length)
      cursor.remaining = 1;
    return window_match(text, detail::Mode::search, 0);
  }
  if (data->universal) {
    cursor.remaining = 1;
    Match m;
    data->universal->apply(text, p.names.size(), m.small.data());
    if (!data->group_names.empty()) m.owner = data;
    return m;
  }
  if (data->separator.exact)
    return Match(
        data->separator.locate<true>(data->program, text, 0, cursor.window.end));
  if (data->routes.probe == detail::EntryPlan::Probe::one_pass) {
    cursor.remaining = 1;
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
        base::make_box<detail::Frontier>(p, *data->large->entry);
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

inline void Regex::advance(rexc::View text, size_t start, Match& current,
                           detail::RangeCursor<Regex>& cursor) const {
  // A token transition identifies the only participating group and
  // can update the inline span without constructing a temporary Match.
  if (current.single) {
    if (auto tokens = data->engine.get<detail::TokenDfa>())
      if (tokens->search(data->program, text, start, current.small[0],
                         current.single))
        return;
  }
  if (detail::is_triple(data->scan)) {
    current.small[0] = data->next_triple(text, start, cursor);
    return;
  }
  if (data->edge && data->edge->kind == detail::EdgeScan::word_run) {
    current.small[0] = detail::WordRuns::next(text, start, data->edge->length);
    return;
  }
  if (data->scan != detail::ScanKind::general) {
    current.small[0] = data->scan_simple<true>(text, start, cursor);
    return;
  }
  advance_match(text, start, current, cursor);
}

// Keep scratch for replacing a full Match off the span-only paths.
[[gnu::noinline]] inline void Regex::advance_match(
    rexc::View text, size_t start, Match& current,
    detail::RangeCursor<Regex>& cursor) const {
  if (data->engine.get<detail::TokenDfa>()) {
    current = search(text, start);
    return;
  }
  if (data->anchored_width ||
      (start == text.size() && data->program.min_bytes)) {
    current.finish();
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
    current.small[0] = data->separator.locate<true>(data->program, text, start,
                                                    cursor.window.end);
    return;
  }
  if (cursor.scanner) {
    current.small[0] = next_span(text, start, cursor);
    return;
  }
  if (data->empty_after && text.size() - start < data->empty_after) {
    cursor.remaining = text.size() - start + 1;
    current = Match(text.substr(start, 0));
    return;
  }
  if (data->fixed_pair) {
    current.small[0] = data->fixed_pair->search(
        data->program, data->classes.get(), text.substr(start));
    return;
  }
  if (data->sparse.ascii >= 0) {
    current = search(text, start);
    return;
  }
  // A non-empty fixed window cannot match again at end of input.
  // Only clear inline results here. Larger capture banks use run().
  if (data->window && data->window->anchored) {
    current.small[0].reset();
    return;
  }
  if (start >= text.size() &&
      data->program.names.size() <= current.small.size() &&
      (data->window || data->sequence.end_run.length ||
       (data->program.straight && data->program.length))) {
    current.small[0].reset();
    return;
  }
  if (auto keywords = data->engine.get<detail::Keywords>()) {
    current.small[0] = keywords->next(text, start, current.single, cursor,
                                      [](size_t) { return true; });
    return;
  }
  if (data->large && data->program.code.size() > detail::limit) {
    // A range owns each result, so a copy taken by the caller remains
    // valid after increment. Only the thread banks are iterator-local.
    auto n = data->program.names.size();
    auto out =
        current.large.empty() ? current.small.data() : current.large.data();
    base::fill_n(out, n, detail::Capture{});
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
}

[[gnu::always_inline]] inline detail::Range<Regex> Regex::find_all(
    rexc::View text) const {
  if (text.size() < data->program.min_bytes || data->rejects(text, 0) ||
      (data->final_range.hi >= 0 &&
       detail::next_in(text, 0, data->final_range) == detail::View::npos))
    return {};
  using Start = detail::EntryPlan::RangeStart;
  const auto kind = data->routes.range_start;
  // Resolve cheap guards here. The remaining routes need a verifier
  // or a cursor and can stay out of the length-rejection path.
  switch (kind) {
    case Start::fixed_boundary:
      if (!data->chain->accepts_boundary(text, data->program.min_bytes))
        return {};
      return {*this, text};
    case Start::dictionary: {
      const auto& dict = *data->large->dictionary;
      if (text.size() < dict.min_width()) return {};
      if (text.size() / 2 >= dict.min_width()) return {*this, text};
      auto hit = dict.run(text, detail::Mode::search, 0);
      return hit ? detail::Range<Regex>(*hit) : detail::Range<Regex>();
    }
    case Start::suffix: {
      // A nonempty match ending at EOF cannot have a successor.
      auto hit = data->edge->suffix(data->program, text, 0);
      return hit ? detail::Range<Regex>(*hit) : detail::Range<Regex>();
    }
    case Start::short_tail:
      if (text.size() <= detail::SearchPolicy::short_range_max) {
        const auto tail = char(data->filter.byte);
#ifdef REXC_DETAIL_AVX2
        if (text.size() >= 33) {
          // Every possible tail except byte zero has a predecessor.
          // A unique lane proves its start without another scan.
          auto only = detail::unique_lane(text.size() - 1, [&](size_t i) {
            return detail::ByteMask::equal(text.data() + i + 1,
                                           data->filter.byte);
          });
          if (!only) return {*this, text};
          if (*only == detail::View::npos ||
              !(data->classes[static_cast<unsigned char>(text[*only])] & 1))
            return {};
          return detail::Range<Regex>(text.substr(*only, 2));
        }
#endif
        auto at = text.find(tail, 1);
        if (at == detail::View::npos) return {};
        if ((data->classes[static_cast<unsigned char>(text[at - 1])] & 1) &&
            text.find(tail, at + 2) == detail::View::npos)
          return detail::Range<Regex>(text.substr(at - 1, 2));
      }
      return {*this, text};
    case Start::normal:
      return {*this, text};
    case Start::fixed: {
      const auto& fixed = data->direct;
      if (text.size() < fixed.length ||
          (fixed.begin && fixed.end && text.size() != fixed.length))
        return {};
      auto hit = text.substr(fixed.begin ? 0 : text.size() - fixed.length,
                             fixed.length);
      auto fn = data->native.get();
#ifdef REXC_DETAIL_AVX2
      if (fixed.verify(hit, fn))
#else
      if (fn ? fn(hit.data(), hit.size()) : fixed.test(hit))
#endif
        return detail::Range<Regex>(hit);
      return {};
    }
    case Start::compact:
      if (text.size() != data->program.length) return {*this, text};
      [[fallthrough]];
    case Start::whole:
      if (text.empty()) return {*this, text};
      return test(text) ? detail::Range<Regex>(text) : detail::Range<Regex>();
    case Start::leading_run: {
      // An absolute anchor and disjoint first two classes leave
      // exactly one possible exit from the leading greedy loop.
      auto& p = data->program;
      if (auto end = data->routes.leading_end;
          end && (text.empty() || text.back() != char(end)))
        return {};
      auto& skip = p.sets[data->routes.leading_skip];
      size_t pos = 0;
      while (pos < text.size() &&
             skip.has(static_cast<unsigned char>(text[pos])))
        ++pos;
      if (pos == text.size() || !p.sets[data->routes.leading_need].has(
                                    static_cast<unsigned char>(text[pos])))
        return {};
      return {*this, text};
    }
    case Start::required:
      if (text.size() > data->program.min_bytes &&
          !data->prefilter.possible(text, 0))
        return {};
      return {*this, text};
    case Start::short_literal:
    case Start::short_class:
    case Start::short_pair:
      if (text.size() <= detail::SearchPolicy::short_range_max)
        return short_range(text);
      if (kind != Start::short_literal || data->direct.length < 16)
        return {*this, text};
      break;
    default:
      break;
  }
  return start_range(text);
}

// GCC otherwise spills the full iterator frame on a length-only miss.
#if defined(__GNUC__) && !defined(__clang__)
[[gnu::noinline]]
#else
[[gnu::always_inline]]
#endif
inline detail::Range<Regex> Regex::start_range(rexc::View text) const {
  using Start = detail::EntryPlan::RangeStart;
  switch (data->routes.range_start) {
    case Start::short_context:
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
      if (text.size() <= detail::SearchPolicy::short_range_max) {
        detail::LiteralCursor cursor;
        auto hit = data->literal.context(text, 0, cursor, data->classes.get());
        if (!hit) return {};
        if (text.size() - detail::match_end(text, *hit) <
            data->program.min_bytes)
          return detail::Range<Regex>(*hit);
      }
#endif
      break;
    case Start::short_literal:
#ifdef REXC_DETAIL_AVX2
      if (data->direct.length >= 16 &&
          text.size() > detail::SearchPolicy::short_range_max) {
        auto at = data->literal.first_start(text, data->direct.length);
        if (at == detail::View::npos) return {};
        if (at < text.size())
          return detail::Range<Regex>(text.substr(at, data->direct.length));
        break;
      }
#elif defined(REXC_DETAIL_NEON)
      // For long words a single sparse probe can prove either a miss
      // or a unique match at the end. Dense inputs use the normal cursor.
      if (text.size() > detail::SearchPolicy::short_range_max &&
          data->direct.length >= 16 &&
          static_cast<unsigned char>(data->literal.bytes[0]) < 128) {
        const auto n = data->direct.length;
        if (text.size() < n) return {};
        auto at = detail::sparse_byte(text.substr(0, text.size() - n + 1), 0,
                                      data->literal.bytes[0]);
        if (at == detail::View::npos) return {};
        if (text.size() - at < n * 2 &&
            text.substr(at, n) == detail::View(data->literal.bytes, n))
          return detail::Range<Regex>(text.substr(at, n));
      }
#endif
      break;
    case Start::branch:
      if (data->engine.get<detail::BranchFilter>()->candidate(
              data->program, text) == detail::View::npos)
        return {};
      break;
    default:
      break;
  }
  return {*this, text};
}

// Prove a singleton before retaining the regex. Keep the two scans out
// of the general iterator setup and bound duplicate work on dense inputs.
#if defined(__GNUC__) && !defined(__clang__)
[[gnu::noinline]]
#else
[[gnu::always_inline]]
#endif
inline detail::Range<Regex> Regex::short_range(detail::View text) const {
  using Start = detail::EntryPlan::RangeStart;
  static_assert(detail::SearchPolicy::short_range_max <= 96);
  if (data->routes.range_start == Start::short_pair) {
    auto scan = [&](detail::View s) {
      return data->fixed_pair->short_search(data->program, s);
    };
    auto hit = scan(text);
    if (!hit) return {};
    auto end = detail::match_end(text, *hit);
    if (end == text.size() || !scan(text.substr(end)))
      return detail::Range<Regex>(*hit);
  } else if (data->routes.range_start == Start::short_literal) {
    const bool triple = data->scan != detail::ScanKind::plain;
    const auto n = triple ? 3u : data->direct.length;
    if (text.size() < n) return {};
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    // For a single byte or three literal predicates the mask proves
    // the entire match. Only ambiguous inputs need the normal cursor.
    const auto starts = text.size() - n + 1;
#ifdef REXC_DETAIL_AVX2
    constexpr size_t triple_lanes = 16;
#else
    constexpr size_t triple_lanes = 32;
#endif
    if ((n == 1 && starts >= 32) || (triple && starts >= triple_lanes)) {
      const auto& literal = data->literal;
      auto only =
          triple
              ? literal.unique<3>(
                    text, data->scan == detail::ScanKind::folded_triple ? 32 : 0)
              : literal.unique<1>(text);
      if (!only) return {*this, text};
      if (*only == detail::View::npos) return {};
      return detail::Range<Regex>(text.substr(*only, n));
    }
    if (triple) return {*this, text};
    // A unique suffix byte leaves only one full window to verify.
    // Dense candidates continue through the normal short scanner.
    if (n >= 16 && starts >= 32) {
      const auto& literal = data->literal;
      auto only = detail::unique_lane(starts, [&](size_t i) {
        return detail::ByteMask::equal(text.data() + i + n - 1,
                                       literal.bytes[n - 1]);
      });
      if (only) {
        if (*only == detail::View::npos) return {};
        if (__builtin_memcmp(text.data() + *only, literal.bytes, n)) return {};
        return detail::Range<Regex>(text.substr(*only, n));
      }
    }
#endif
    auto scan = [&](size_t start) {
      return data->literal.search_short(text, start, n, data->filter);
    };
    auto hit = scan(0);
    if (!hit) return {};
    auto end = detail::match_end(text, *hit);
    if (text.size() - end < n || !scan(end)) return detail::Range<Regex>(*hit);
  } else {
#ifdef REXC_DETAIL_AVX2
    if (text.size() >= 32) {
      const auto& run = data->run;
      auto only =
          run.starts.b >= 0
              ? run.starts.singleton(text)
              : detail::unique_lane(text.size(), [&](size_t i) {
                  return detail::ByteMask{data->program.sets[run.tail]}.mask(
                      text.data() + i);
                });
      if (!only) return {*this, text};
      if (*only == detail::View::npos) return {};
      return detail::Range<Regex>(text.substr(*only, 1));
    }
#endif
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
  // A literal has an independent SIMD search and an optional full-test
  // verifier. A prefix comparison never needs to publish or read it.
  if (plan.active && data->scan != detail::ScanKind::general) {
    if (mode == detail::Mode::search) return data->literal_search(s, start);
    auto hit = s.substr(0, length);
    return hit == detail::View(data->literal.bytes, length)
               ? detail::Capture(hit)
               : detail::Capture{};
  }
  if (plan.active && plan.end) start = base::max(start, s.size() - length);
  // An empty fixed plan has no predicates. Its optional native verifier
  // can be published concurrently by a status query.
  if (!length)
    return start <= last ? detail::Capture(s.substr(start, 0))
                         : detail::Capture{};
  auto fn = data->native.get();
  for (; start <= last; ++start) {
    start = data->filter.next(s, start, last);
    if (start == rexc::View::npos) break;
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
  // An early accepting DFA row can answer before entering the search
  // machinery. For expressions with word assertions, the surrounding
  // non-word bytes must agree with the DFA's start and EOF context.
  if (data->early_prefix && text.size() >= 16) {
    auto bytes = reinterpret_cast<const unsigned char*>(text.data());
    size_t i = 0;
    if (data->word_prefix)
      while (i < 7 && !detail::word(bytes[i])) ++i;
    size_t stop = i + 8;
    unsigned state = 0;
    do {
      state = p.edges.data()[state * p.width + p.classes[bytes[i++]]];
      if (p.rows.data()[state].accept &&
          (!data->word_prefix || !detail::word(bytes[i])))
        return true;
    } while (i < stop);
  }
  if (auto scanner = data->scanner()) {
    // A split after the required substring can still rule out every
    // candidate, even when that substring is a common field separator.
    if (text.size() >= detail::SearchPolicy::witness_min &&
        p.code.size() <= detail::limit) {
      const auto& plan = data->witness_plan();
      if (plan.branch && plan.interior(p, text, true) == detail::View::npos)
        return false;
    }
    if (auto found = scanner->contains(p, text)) return *found;
  }
  auto start = data->candidate(text, true);
  if (start == detail::View::npos) return false;
  if (auto keywords = data->engine.get<detail::Keywords>()) {
    size_t group;
    return bool(
        keywords->search(text, start, group, [](size_t) { return true; }));
  }
  // A surviving interior marker often gives the exact start. Try a
  // bounded prefix on the existing DFA before allocating a frontier.
  // Only assertion-free acceptance is independent of the surrounding
  // bytes. A failed guess never advances the real search.
  if (start && !p.rows.empty() && !data->witness_plan().assertions) {
    int state = 0;
    for (unsigned char c : text.substr(start, 64)) {
      state = p.edges[state * p.width + p.classes[c]];
      if (p.rows[state].accept) return true;
    }
  }
  if (auto ok = data->row_probe(text, start)) return *ok;
  if (data->routes.use_witness())
    if (auto ok =
            data->count_rows<detail::CountDfa::Query::contains>(text, start))
      return *ok != 0;
  detail::Capture hit;
  base::Vec<size_t> scratch;
  detail::LargePlan::threads<false>(p, text, detail::Mode::search, start, &hit,
                                    scratch, detail::LargePlan::Bytes{p});
  return bool(hit);
}

inline bool Regex::contains(rexc::View text) const {
  using Probe = detail::EntryPlan::Probe;
  const auto& p = data->program;
  if (data->rejects(text, 0) || text.size() < p.min_bytes) return false;
  switch (data->routes.probe) {
    case Probe::simple:
      if (data->edge && data->edge->kind == detail::EdgeScan::word_run)
        return detail::WordRuns::contains(text, data->edge->length);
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
      data->match_end(text, true, 0, hit);
      return bool(hit[0]);
    }
    case Probe::window: {
      if (p.straight) return data->linear_prefix(text);
      detail::Capture hit[detail::inline_slots];
      data->window->match(p, text, detail::Mode::search, 0, hit,
                          data->native.get());
      return bool(hit[0]);
    }
    case Probe::sparse_column:
      return bool(data->sparse.search(p, text));
    case Probe::direct: {
      if (data->direct.active && !data->direct.length && !data->direct.run)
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
      base::Vec<size_t> scratch;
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
      auto start = data->candidate(text, true);
      if (start == detail::View::npos) return false;
      start = data->prefilter.next_candidate(text, start);
      if (start == detail::View::npos) return false;
      if (auto ok = data->row_probe(text, start)) return *ok;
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
    case Probe::choice: {
      detail::Capture hits[2];
      data->engine.get<detail::ChoiceWindow>()->search(text, 0, hits);
      return bool(hits[0]);
    }
    case Probe::general:
      break;
  }
  return probe_general(text);
}

inline bool Regex::operator()(rexc::View text) const { return test(text); }

inline Match Regex::search(rexc::View s, Captures& caps) const {
  return dispatch<Output::captures>(s, 0, &caps);
}

inline size_t Regex::capture_count() const {
  return data->program.names.captures();
}

inline size_t Regex::code_size() const {
  return (data->chain && data->chain->native ? data->chain->native->k.bytes
                                             : 0) +
         data->native_size() + (data->hot ? data->hot->bytes.load() : 0) +
         (data->one_pass && data->one_pass->native
              ? data->one_pass->native->k.bytes
              : 0) +
         (data->tagged ? data->tagged->k.bytes : 0);
}

inline JitStatus Regex::jit_status() const {
  const auto& verifier = data->verifier();
  return code_size() ? JitStatus::ready : verifier.status();
}

inline bool Regex::test(rexc::View s) const {
  if (data->chain)
    return s.size() >= data->program.min_bytes &&
           data->chain->match(s, 0, nullptr, true);
  if (!data->direct.length && data->direct.active && !data->direct.run)
    return s.empty();
  if (data->run_max) return bool(data->counted(s, detail::Mode::full, 0));
  if (data->scan == detail::ScanKind::optional_run)
    return data->scan_simple(s, 0)->size() == s.size();
  if (detail::ClassRun::simd && data->run.head >= 0 && s.size() >= 9)
    return data->run.test(data->program, s);
  if (auto fn = data->verifier().get()) {
    if (auto period = detail::repeated_period(data->program, s))
      return data->program.rows[detail::run_state(data->program, s, period)]
          .accept;
    return fn(s.data(), s.size());
  }
  if (data->window && data->program.straight)
    return s.size() == data->window->length && data->linear_prefix(s);
  if (data->sequence.end_run.length) {
    detail::Capture hit[2];
    data->match_end(s, false, 0, hit);
    return bool(hit[0]);
  }
  if (data->scan == detail::ScanKind::run) {
    detail::Capture hit;
    detail::scan_run(data->program, s, detail::Mode::full, 0, &hit);
    return hit.has_value();
  }
  if (data->complete_scan()) return data->anchored_scan(s, true).has_value();
  if (data->direct.active) return data->direct.test(s);
  if (data->one_pass && data->one_pass->anchored && !data->one_pass->speculative)
    return data->one_pass->match<false>(data->program, s, nullptr);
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
  if (data->scan == detail::ScanKind::choices)
    return bool(data->alternatives().anchored(s, true));
  if (auto choice = data->engine.get<detail::ChoiceWindow>())
    return choice->anchored(s, true, nullptr);
  if (data->large) return bool(run<detail::Mode::full>(s));
  const auto& p = data->engine.full_program(data->program);
  if (p.rows.empty()) return detail::test_threads(data->program, s);
  return detail::test(p, s);
}

// These verifiers always write into inline slots. Only named captures
// require the result to keep the compiled expression alive.
inline Match Regex::window_match(detail::View text, detail::Mode mode,
                                 size_t start) const {
  Match m;
  if (data->window && data->program.straight) {
    auto& w = *data->window;
    if (start || (mode == detail::Mode::full && text.size() != w.length) ||
        !data->linear_prefix(text))
      return m;
    m.small[0] = text.substr(0, w.length);
    for (size_t i = 1; i < data->program.names.size(); ++i)
      m.small[i] = text.substr(w.length - w.tags[2 * i],
                               w.tags[2 * i] - w.tags[2 * i + 1]);
  } else if (data->window)
    data->window->match(data->program, text, mode, start, m.small.data(),
                        data->native.get());
  else
    data->match_end(text, mode == detail::Mode::search, start, m.small.data());
  if (m.small[0] && !data->group_names.empty()) m.owner = data;
  return m;
}

inline Match Regex::chain_match(detail::View text, bool full) const {
  Match m;
  if (text.size() >= data->program.min_bytes &&
      data->chain->match(text, data->program.names.size(), m.small.data(),
                         full) &&
      !data->group_names.empty())
    m.owner = data;
  return m;
}

template <detail::Mode entry, class Trace>
inline Match Regex::run(rexc::View s, size_t start, Captures* caps,
                        Trace trace) const {
  auto mode = entry;
  Match m;
  const auto& p = data->program;
  if (data->run_max) {
    trace("counted run");
    return Match(data->counted(s, mode, start));
  }
  if (data->scan == detail::ScanKind::optional_run) {
    auto hit = data->scan_simple(s, start);
    if (mode == detail::Mode::full && (!hit || hit->size() != s.size()))
      return {};
    return Match(hit);
  }
  if (mode != detail::Mode::search && data->complete_scan())
    return Match(data->anchored_scan(s, mode == detail::Mode::full));
  if (data->sequence.end_run.length || data->window) {
    trace("anchored window");
    return window_match(s, mode, start);
  }
  auto n = p.names.size();
  if (start > s.size() || s.size() - start < p.min_bytes) {
    trace("reject bounds");
    return m;
  }
  // The recipe proves the preferred path on a successful full match.
  // A shorter run can still succeed through a different exit.
  if (mode == detail::Mode::full && data->literal_cycle &&
      data->literal_cycle->match(s)) {
    trace("cycle captures");
    data->literal_cycle->tags.apply(s, n, m.small.data());
    if (!data->group_names.empty()) m.owner = data;
    return m;
  }
  if (mode == detail::Mode::search) {
    if (data->empty_after && s.size() - start < data->empty_after) {
      trace("empty alternative");
      return Match(s.substr(start, 0));
    }
    if (data->chain) {
      trace("anchored chain");
      return start ? Match{} : chain_match(s);
    }
    if (data->word_choices &&
        (!start || !detail::word(static_cast<unsigned char>(s[start - 1])))) {
      trace("word choices");
      m.small[0] = data->word_choices->next(s, start, m.single);
      if (m.small[0] && !data->group_names.empty()) m.owner = data;
      return m;
    }
    if (data->sparse.ascii >= 0) {
      trace("sparse column");
      return Match(data->sparse.search(p, s.substr(start)));
    }
    if (data->fixed_pair) {
      trace("fixed pair");
      return Match(
          data->fixed_pair->search(p, data->classes.get(), s.substr(start)));
    }
  }
  if (data->row_match(s, mode, start, m.small.data())) {
    trace("capture rows");
    if (m.small[0] && !data->group_names.empty()) m.owner = data;
    return m;
  }
  if (auto scanner = mode == detail::Mode::search ? data->scanner() : nullptr) {
    detail::Capture hit;
    trace("bidirectional DFA");
    if (scanner->search(p, s, start, hit)) {
      if (!hit || n == 1) return Match(hit);
      trace("extract captures");
      s = *hit;
      mode = detail::Mode::full;
      start = 0;
    }
  }
  if (data->one_pass &&
      (data->one_pass->anchored || mode == detail::Mode::full)) {
    trace("one pass");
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
    trace("whole test");
    if (!start && test(s)) m.small[0] = s;
    return m;
  }
  if (mode == detail::Mode::search && data->lines.set >= 0) {
    trace("lines");
    return Match(data->lines.search(
        s, start, [&](auto line) { return data->accepts_line(p, line); }));
  }
  if (auto tokens = data->engine.get<detail::TokenDfa>();
      mode == detail::Mode::search && tokens) {
    trace("token DFA");
    if (tokens->search(p, s, start, m.small[0], m.single)) {
      m.owner = data;
      return m;
    }
    m.single = 0;
  }
  if (auto fixed = data->engine.get<detail::FixedMask>();
      mode == detail::Mode::search && fixed) {
    trace("fixed mask");
    return Match(fixed->search(s, start));
  }
  if (data->scan == detail::ScanKind::choices) {
    if (mode == detail::Mode::search) return Match(data->scan_simple(s, start));
    return Match(data->alternatives().anchored(s, mode == detail::Mode::full));
  }
  if (auto keys = data->engine.get<detail::KeyChoices>()) {
    trace("key choices");
    if (mode == detail::Mode::search) return Match(keys->search(p, s, start));
    if (p.rows.empty())
      return Match(keys->anchored(p, s, mode == detail::Mode::full));
  }
  if (auto keywords = data->engine.get<detail::Keywords>();
      mode == detail::Mode::search && keywords) {
    trace("keywords");
    m.small[0] =
        keywords->search(s, start, m.single, [](size_t) { return true; });
    if (n > 1) m.owner = data;
    return m;
  }
  if (data->universal) {
    trace("universal captures");
    if (!start) {
      data->universal->apply(s, n, m.small.data());
      m.owner = data;
    }
    return m;
  }
  if (auto branches = data->engine.get<detail::BranchFilter>();
      mode == detail::Mode::search && branches) {
    trace("branch filter");
    if (!start) start = branches->candidate(p, s);
    if (start == detail::View::npos) return m;
    branches->search(p, s, start, m.small.data());
    if (n > 1 && m.small[0]) m.owner = data;
    return m;
  }
  auto ordered = data->engine.get<detail::OrderedScan>();
  if (mode == detail::Mode::search && n == 1 && ordered &&
      ordered->search<false>(p, s, start, m.small.data())) {
    trace("ordered scan");
    return m;
  }
  if (auto choice = data->engine.get<detail::ChoiceWindow>()) {
    trace("choice window");
    if (mode == detail::Mode::search)
      choice->search(s, start, m.small.data());
    else
      choice->anchored(s, mode == detail::Mode::full, m.small.data());
    if (m.small[0] && !data->group_names.empty()) m.owner = data;
    return m;
  }
  if (mode == detail::Mode::search && n > 1) {
    trace("capture prefilter");
    start = data->prefilter.next_candidate(s, start);
    if (start == detail::View::npos) return m;
    if (ordered && ordered->search<false>(p, s, start, m.small.data())) {
      trace("ordered scan");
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
      trace("span captures");
      data->spans->match(p, s, m.small.data(), data->sequence.required, verify);
      if (m.small[0]) m.owner = data;
      return m;
    }
    if (detail::reject_captures(p, s, data->sequence.required, verify)) return m;
  }
  if (n > 1) m.owner = data;
  if (data->tagged && (n > 1 || mode != detail::Mode::full)) {
    trace("tagged JIT");
    auto budget = s.size() - start;
    if (data->tagged_match(s, mode, start, m.small.data(), budget)) return m;
  }
  if (data->large || n > m.small.size()) {
    base::Vec<size_t> local;
    auto& scratch = caps ? caps->scratch : local;
    auto out = m.prepare(n, caps ? &caps->values : nullptr);
    if (data->large) {
      trace("large program");
      data->large->run(p, s, mode, start, out, scratch, trace);
    } else {
      trace("Thompson NFA");
      scratch.resize(detail::bank_words(p.code.size(), n));
      detail::execute<true>(p, s, mode, start, scratch.data(), out);
    }
    if (caps && n > m.small.size()) m.borrowed = out;
    return m;
  }
  auto fixed_match = [&](rexc::View hit) {
    m.small[0] = hit;
    for (size_t i = 1; i < n; ++i) {
      auto pos = data->offsets[2 * i];
      if (pos != UINT16_MAX)
        m.small[i] = hit.substr(pos, data->offsets[2 * i + 1] - pos);
    }
  };
  if (mode == detail::Mode::full && (n == 1 || p.straight)) {
    trace("fixed captures");
    if (test(s)) fixed_match(s);
  } else if (data->direct.run) {
    trace("class run");
    detail::scan_class(data->direct.ranges[0], data->direct.length, s, mode,
                       start, m.small.data());
  } else if (data->direct.active || data->verify_fixed) {
    trace("fixed verifier");
    if (auto hit = fixed_search(s, mode, start)) fixed_match(*hit);
  } else if (mode == detail::Mode::search && data->run.head < 0 &&
             data->run.tail >= 0 && p.straight && data->filter.byte < 0) {
    trace("byte class");
    auto pos = data->run.locate(p, s, start);
    if (pos != rexc::View::npos) m.small[0] = s.substr(pos, 1);
  } else if (mode == detail::Mode::search && data->delimited) {
    trace("delimited");
    auto v = data->delimited->search(p, s, start);
    if (!v.empty()) m.small[0] = v;
  } else if (mode == detail::Mode::search && data->suffix) {
    trace("suffix");
    auto v = data->suffix->search(p, s, start);
    if (!v.empty()) m.small[0] = v;
  } else if (p.run_set >= 0) {
    trace("run");
    detail::scan_run(p, s, mode, start, m.small.data());
  } else if (p.straight) {
    trace("straight");
    detail::straight_match(p, s, mode, start, m.small.data(), data->filter);
  } else {
    if (data->sequence.match(p, s, mode == detail::Mode::search,
                             mode == detail::Mode::full, start, m.small.data(),
                             [&](auto& c) { return c.interpret(p); })) {
      trace("sequence");
      return m;
    }
    data->simulate(s, mode, start, m.small.data(),
                   caps ? &caps->scratch : nullptr, trace);
  }
  return m;
}

}  // namespace bytes
}  // namespace rexc

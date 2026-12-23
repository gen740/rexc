#pragma once
#include "detail/api/capture_slots.hh"
#include "detail/base/storage.hh"
#include "detail/unicode/scalar_plan.hh"

namespace rexc::unicode {

class Regex;
class Match;

}  // namespace rexc::unicode

namespace rexc::detail {

template <>
struct RangeCursor<unicode::Regex> {
  base::Vec<size_t> scratch;
  unicode::impl::ScalarColumns::Cursor projection;
  const unicode::impl::ScalarSingle* singles = nullptr;
  size_t ascii_remaining = 0;
  bool ascii_words = false, columns = false, excluded = false, tags = false;
  bool anchored = false;

  bool drain(base::Option<unicode::Match>& current);
};

}  // namespace rexc::detail

namespace rexc::unicode {

class Match : private detail::CaptureSlots {
  friend struct detail::RangeCursor<Regex>;
  friend class Regex;
  base::Shared<impl::Plan> plan;
  detail::Capture resolve_slot(size_t i) const;
  rexc::View subject;
  detail::AsciiTags::Offsets offsets{};

 public:
  [[gnu::always_inline]] detail::Capture operator[](size_t i) const {
    if (i && !subject.empty()) {
      if (i >= detail::AsciiTags::slots) return {};
      auto a = offsets[2 * i], b = offsets[2 * i + 1];
      if (b == detail::AsciiTags::absent || a > b) return {};
      return rexc::View(subject.data() + a, b - a);
    }
    if (single) return alternative(i);
    // Anonymous anchored chains own all of their inline slots. A failed
    // chain can have partial captures, but never a complete span.
    if (!plan)
      return small[0] && i < small.size() ? small[i] : detail::Capture{};
    if (i >= plan->program.names.size()) return {};
    if (i && deferred) return resolve_slot(i);
    return slot(i);
  }

  detail::Capture operator[](rexc::View name) const {
    if (!plan) return {};
    return (*this)[detail::lookup(plan->source, plan->program.names, name)];
  }

  explicit operator bool() const { return bool((*this)[0]); }

  rexc::View view() const { return (*this)[0].value(); }
};

class Captures {
  friend class Regex;
  base::Vec<size_t> scratch;
};

class Regex : public detail::BufferInput<Regex> {
  friend class Match;
  friend struct detail::Diagnostics;

  explicit Regex(base::Shared<impl::Plan> p) : plan(base::move(p)) {}

  using View = rexc::View;
  using Mode = detail::Mode;
  using Scratch = base::Vec<size_t>;
  base::Shared<impl::Plan> plan;

  // Repeated anchored calls with no subgroups can produce a span
  // directly from an already initialized table. The first call follows
  // the ordinary planner and never pays a second initialization cost.
  [[gnu::always_inline]] bool anchored_span(View s, Mode mode,
                                            detail::Capture& out) const {
    auto table = plan->rows.loaded();
    if (!table) return false;
    if ((mode == Mode::prefix || s.size() < 192) &&
        table->hot.probe(s, mode, out, *table))
      return true;
    return table->run(plan->program, s, mode, 0, &out, *table);
  }

  template <Mode mode>
  [[gnu::always_inline]] Match anchored_match(View s) const {
    detail::Capture hit;
    if (anchored_span(s, mode, hit)) {
      Match result;
      result.small[0] = hit;
      return result;
    }
    Scratch scratch;
    return run(s, mode, 0, scratch);
  }

  template <class Trace = detail::IgnoreRoute>
  Match search_at(View s, size_t pos, Scratch& scratch, Trace trace = {}) const {
    if (plan->word_literal) {
      Match m;
      trace("word literal");
      m.small[0] = plan->word_literal->search(s, pos, impl::word);
      return m;
    }
    if (!pos) {
      if (auto table = plan->rows.loaded()) {
        Match m;
        if (table->hot.search(s, m.small[0], *table)) {
          trace("hot rows");
          return m;
        }
      }
    }
    if (!plan->possible(s)) {
      trace("reject filter");
      return {};
    }
    return run(s, Mode::search, plan->start_offset(s, pos), scratch, trace);
  }

  bool padded_search(View s, size_t pos, Match& m) const {
    return plan->padded.search(
        plan->alphabet, s, pos, m.small.data(),
        [&](size_t i) { return plan->boundary_at(s, i); });
  }

  template <class Trace = detail::IgnoreRoute>
  Match run(View s, Mode mode, size_t pos, Scratch& scratch,
            Trace trace = {}) const {
    Match m;
    if (pos > s.size() || s.size() > plan->max_width ||
        s.size() - pos < plan->program.min_bytes) {
      trace("reject bounds");
      return m;
    }
    if (plan->byte_plan) {
      trace("byte lowering");
      auto& re = *plan->byte_plan;
      auto hit = mode == Mode::full ? re.match(s)
                 : mode == Mode::prefix
                     ? re.prefix(s)
                     : re.dispatch<bytes::Regex::Output::captures>(
                           s, pos, nullptr, trace);
      if (hit) {
        m.plan = plan;
        m.small[0] = hit.view();
      }
      return m;
    }
    const auto& p = plan->program;
    if (mode == Mode::search && plan->lines.set >= 0) {
      m.plan = plan;
      trace("lines");
      m.small[0] = plan->search_line(s, pos);
      return m;
    }
    if (plan->whole_run()) {
      trace("whole run");
      if (pos) return m;
      mode = Mode::full;
    }
    if (p.code.size() == 1 && plan->run.set >= 0 && mode != Mode::search) {
      trace("anchored run");
      auto& r = plan->run;
      size_t end = 0, count = 0;
      while (count < r.maximum && end < s.size()) {
        auto next = end;
        if (!plan->alphabet.sets[r.set].has(utf8::impl::scalar(s, next))) break;
        end = next;
        ++count;
      }
      if (count >= r.minimum && (mode != Mode::full || end == s.size())) {
        m.plan = plan;
        m.small[0] = s.substr(0, end);
      }
      return m;
    }
    if (mode == Mode::search && plan->anchored && pos) {
      trace("reject anchor");
      return m;
    }
    if (plan->gap) {
      trace("gap");
      if (plan->gap->match(s, m.small.data(), [&](int id, int cp) {
            return plan->alphabet.sets[id].has(cp);
          }))
        m.plan = plan;
      return m;
    }
    if (plan->chain) {
      trace("anchored chain");
      if (plan->chain->match(plan->alphabet, s, mode == Mode::full,
                             m.small.data()) &&
          plan->chain->named)
        m.plan = plan;
      return m;
    }
    if (mode == Mode::search && plan->padded.words) {
      trace("padded words");
      if (padded_search(s, pos, m)) m.plan = plan;
      return m;
    }
    if (mode == Mode::search && plan->prefix) {
      trace("prefix");
      size_t end = 0;
      auto initial = pos;
      pos =
          plan->prefix->start(plan->alphabet, s, pos, plan->rows.loaded(), end);
      if (pos == View::npos) return m;
      // Warm transitions for an early hit, including the few bytes
      // preceding the first candidate. Keep long skips intact.
      if (!initial && pos < 64 && !end && !p.names.captures()) pos = 0;
      if (end) {
        m.small[0] = s.substr(pos, end - pos);
        return m;
      }
    }
    const bool use_pairs =
        mode == Mode::search && plan->pairs >= 0 && s.size() - pos >= 256;
    if (mode == Mode::search && !use_pairs &&
        !plan->prefilter.possible(s, pos)) {
      trace("reject required byte");
      return m;
    }
    if (auto ordered = plan->engine.get<detail::OrderedScan>();
        mode == Mode::search && ordered && !use_pairs) {
      auto out = m.prepare(p.names.size());
      const bool used_rows =
          !ordered->skip_run && !plan->alphabet.mixed &&
          s.size() - pos >= detail::SearchPolicy::rows_min &&
          plan->rows.run(p, s, mode, pos, out, plan->alphabet);
      trace(used_rows ? "scalar rows" : "ordered scan");
      if (used_rows || ordered->search<true>(p, s, pos, out)) {
        if (out[0]) m.plan = plan;
        return m;
      }
    }
    if (mode == Mode::search && plan->anchored) mode = Mode::prefix;
    // A capture-free match owns its only span. It has no name or
    // delayed capture to resolve through the compiled expression.
    if (p.names.captures()) m.plan = plan;
    if (mode == Mode::search && plan->words.minimum) {
      trace("word runs");
      m.small[0] = plan->words.next(s, pos);
      return m;
    }
    if (mode == Mode::search && plan->choices) {
      trace("choices");
      m.small[0] = plan->choices->search(p, plan->alphabet, s, pos);
      return m;
    }
    if (auto tokens = plan->engine.get<detail::TokenDfa>();
        mode == Mode::search && tokens) {
      trace("token DFA");
      if (tokens->search(p, s, pos, m.small[0], m.single)) return m;
      m.single = 0;
    }
    if (mode == Mode::search && plan->interior) {
      trace("interior");
      m.small[0] = plan->interior->search(
          plan->alphabet.sets[plan->interior->body], s, pos);
      return m;
    }
    if (auto keywords = plan->engine.get<detail::Keywords>();
        mode == Mode::search && keywords) {
      trace("keywords");
      m.small[0] = keywords->search(
          s, pos, m.single, [&](size_t i) { return plan->boundary_at(s, i); });
      return m;
    }
    if (mode == Mode::search && plan->fixed_width()) {
      trace("fixed span");
      m.small[0] = plan->fixed_span(s, pos);
      return m;
    }
    if (mode == Mode::search && plan->run.set >= 0) {
      trace("class run");
      m.small[0] =
          plan->run.search(plan->alphabet.sets[plan->run.set], s, pos, m.single);
      return m;
    }
    auto out = m.prepare(p.names.size());
    if (!plan->alphabet.mixed &&
        plan->rows.run(p, s, mode, pos, out, plan->alphabet)) {
      trace("scalar rows");
      return m;
    }
    trace(plan->alphabet.mixed ? "mixed NFA"
          : use_pairs          ? "digit NFA"
                               : "scalar NFA");
    if (plan->alphabet.mixed)
      plan->mixed_threads<true>(s, mode, pos, out, scratch);
    else if (use_pairs)
      detail::LargePlan::threads(
          p, s, mode, pos, out, scratch,
          impl::DigitCursor{{plan->alphabet}, plan->pairs});
    else
      detail::LargePlan::threads(p, s, mode, pos, out, scratch,
                                 impl::Cursor{plan->alphabet});
    return m;
  }

  template <class R, class... Options>
  friend detail::CompileResult<R> detail::compile_pattern(rexc::View,
                                                          Options...);

  explicit Regex(View pattern, Error* error)
      : plan(base::Shared<impl::Plan>::make(pattern, true, error)) {}

  Regex(View pattern, Error* error, detail::NoJit)
      : plan(base::Shared<impl::Plan>::make(pattern, false, error)) {}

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

  size_t capture_count() const { return plan->program.names.captures(); }

  JitStatus jit_status() const {
    if (!plan->allow_jit) return JitStatus::disabled;
    return plan->byte_plan ? plan->byte_plan->jit_status()
                           : JitStatus::unsupported;
  }

  [[gnu::always_inline]] Match match(View s) const {
    return anchored_match<Mode::full>(s);
  }

  bool test(View s) const {
    if (plan->byte_plan) return plan->byte_plan->test(s);
    if (!plan->fits(s.size())) return false;
    if (plan->chain) return plan->chain->match(plan->alphabet, s, true, nullptr);
    detail::Capture hit;
    if (anchored_span(s, Mode::full, hit)) return bool(hit);
    Scratch scratch;
    return bool(run(s, Mode::full, 0, scratch));
  }

  bool operator()(View s) const { return test(s); }

  [[gnu::always_inline]] Match prefix(View s) const {
    return anchored_match<Mode::prefix>(s);
  }

  Match search(View s, size_t pos = 0) const {
    Scratch scratch;
    return search_at(s, pos, scratch);
  }

  Match search(View s, Captures& caps) const {
    return search_at(s, 0, caps.scratch);
  }

  bool contains(View s) const {
    if (plan->byte_plan) return plan->byte_plan->contains(s);
    if (!plan->possible(s)) return false;
    if (plan->whole_run() || plan->gap) return test(s);
    if (plan->words.minimum)
      return plan->words.possible_run(s) && plan->words.next(s, 0).has_value();
    auto pos = plan->start_offset(s, 0);
    if (pos > s.size() || (plan->anchored && pos)) return false;
    if (plan->lines.set >= 0) return bool(plan->search_line(s, pos));
    if (plan->fixed_width()) return bool(plan->fixed_span(s, pos));
    if (plan->run.set >= 0 && !plan->anchored) {
      size_t group = 0;
      return bool(
          plan->run.search(plan->alphabet.sets[plan->run.set], s, pos, group));
    }
    if (!plan->prefilter.possible(s, pos)) return false;
    if (plan->chain)
      return plan->chain->match(plan->alphabet, s, false, nullptr);
    if (plan->prefix) {
      size_t end = 0;
      pos = plan->prefix->start(plan->alphabet, s, pos, plan->rows.loaded(), end,
                                true);
      if (pos == View::npos) return false;
      if (end) return true;
    }
    detail::Capture hit;
    const auto& p = plan->program;
    if (auto ordered = plan->engine.get<detail::OrderedScan>())
      if (ordered->search<true, false>(p, s, pos, &hit)) return bool(hit);
    Scratch scratch;
    auto mode = plan->anchored ? Mode::prefix : Mode::search;
    detail::Capture slots[detail::inline_slots];
    if (!plan->alphabet.mixed &&
        plan->rows.run(p, s, mode, pos, slots, plan->alphabet))
      return bool(slots[0]);
    if (plan->alphabet.mixed)
      plan->mixed_threads<false>(s, mode, pos, &hit, scratch);
    else
      detail::LargePlan::threads<false>(p, s, mode, pos, &hit, scratch,
                                        impl::Cursor{plan->alphabet});
    return bool(hit);
  }

  using Range = detail::Range<Regex>;
  Range find_all(View s) const;

 private:
  friend struct detail::Range<Regex>;
  using Cursor = detail::RangeCursor<Regex>;
  Match first(View s, Cursor& cursor) const;
  Match first_general(View s, Cursor& cursor) const;
  void advance(View s, size_t pos, Match& current, Cursor& cursor) const;
  base::Option<size_t> bulk_count(View input) const;
};

// Scalar projection rejects assertions, and the single-scalar plan
// only admits byte predicates, saves and ordered alternatives. Both
// can replay on the winning interval without losing surrounding context.
inline detail::Capture Match::resolve_slot(size_t i) const {
  return Regex(plan).match(view())[i];
}

[[gnu::always_inline]] inline Regex::Range Regex::find_all(View input) const {
  // A failed width check needs neither a shared plan nor an iterator.
  if (!plan->possible(input) || !plan->prefilter.possible(input, 0) ||
      (plan->chain && plan->chain->rejects_prefix(input)))
    return {};
  return {*this, input};
}

[[gnu::always_inline]] inline Match Regex::first(View s, Cursor& cursor) const {
  const auto& p = *plan;
  cursor.anchored = p.anchored;
  if (p.chain) {
    Match current;
    if (!p.start_offset(s, 0) &&
        p.chain->match(p.alphabet, s, false, current.small.data())) {
      if (p.chain->named) current.plan = plan;
    }
    return current;
  }
  return first_general(s, cursor);
}

inline Match Regex::first_general(View s, Cursor& cursor) const {
  const auto& p = *plan;
  if (p.whole_run() || p.gap) return match(s);
  if (auto ordered = p.engine.get<detail::OrderedScan>();
      ordered && ordered->missing_continuation(s))
    return {};
  Match current;
  current.plan = plan;
  cursor.singles = p.single_scanner(s);
  cursor.ascii_words = p.words.ascii_only(s);
  cursor.columns = p.columns && p.columns->project(s, cursor.projection);
  cursor.excluded =
      p.excluded >= 0 && p.program.names.size() == 1 && impl::valid_text(s);
  cursor.tags = !cursor.singles && !cursor.columns && !p.word_alts && p.tags &&
                p.tags->eligible(s) &&
                p.tags->prepare(p.program, *p.engine.get<detail::OrderedScan>());
  if (cursor.tags) current.subject = s;
  advance(s, 0, current, cursor);
  return current;
}

inline void Regex::advance(View s, size_t pos, Match& current,
                           Cursor& cursor) const {
  const auto& p = *plan;
  if (pos && p.anchored) {
    current.finish();
    return;
  }
  // Every dictionary hit writes the same three slots. Retain the plan
  // (including capture names) across hits instead of rebuilding the match.
  if (p.padded.words) {
    pos = p.start_offset(s, pos);
    if (pos > s.size() || s.size() - pos < p.program.min_bytes ||
        !padded_search(s, pos, current))
      current.finish();
    return;
  }
  if (cursor.tags) {
    if (p.tags->search(p.program, s, pos, current.small[0], current.offsets))
      return;
    cursor.tags = false;
  }
  if (auto ordered = p.engine.get<detail::OrderedScan>();
      ordered && ordered->skip_run &&
      p.program.names.size() <= current.small.size()) {
    pos = p.start_offset(s, pos);
    current.small[0].reset();
    if (ordered->search<true>(p.program, s, pos, current.small.data())) return;
    current = run(s, Mode::search, pos, cursor.scratch);
    return;
  }
  if (cursor.ascii_words) {
    current.small[0] = detail::WordRuns::next(s, pos, p.words.minimum);
    return;
  }
  pos = p.start_offset(s, pos);
  if (p.words.minimum && p.words.minimum < 8) {
    // A previous whole word ended at a proven scalar and word boundary.
    // Keep the match and its plan alive across subsequent words.
    current.small[0] = p.words.next(s, pos, true);
    return;
  }
  if (p.byte_plan) {
    current.small[0] = p.byte_plan->span(s, pos);
    return;
  }
  if (cursor.excluded) {
    auto end = base::min(s.size(), s.find(char(p.excluded), pos));
    current.small[0] = s.substr(pos, end - pos);
    return;
  }
  if (p.run.set >= 0) {
    // An ASCII run can be drained one byte at a time without another
    // dispatch or a repeated Unicode page initialization check.
    if (p.run.minimum == 1 && p.run.maximum == 1 && p.run.groups.empty()) {
      auto limit = pos + base::min<size_t>(s.size() - pos, 64);
      while (pos < limit && static_cast<unsigned char>(s[pos]) < 128) {
        if (p.run.table[static_cast<unsigned char>(s[pos])]) {
          size_t end = pos + 1;
          while (end < limit && static_cast<unsigned char>(s[end]) < 128 &&
                 p.run.table[static_cast<unsigned char>(s[end])])
            ++end;
          current.small[0] = s.substr(pos, 1);
          cursor.ascii_remaining = end - pos - 1;
          return;
        }
        ++pos;
      }
    }
    current.small[0] =
        p.run.search(p.alphabet.sets[p.run.set], s, pos, current.single);
    return;
  }
  if (cursor.columns) {
    detail::Capture span;
    if (p.columns->next(s, cursor.projection, span)) {
      current.small[0] = span;
      current.deferred = p.program.names.size() > 1;
      return;
    }
    cursor.columns = false;
  }
  if (p.word_alts) {
    current.small[0] = p.word_alts->next(p.alphabet, s, pos, current.single);
    return;
  }
  if (cursor.singles && pos < s.size()) {
    auto end = cursor.singles->next(s, pos, cursor.ascii_remaining);
    if (end != pos) {
      current.small[0] = s.substr(pos, end - pos);
      current.deferred = p.program.names.size() > 1;
      return;
    }
  }
  if (auto tokens = p.engine.get<detail::TokenDfa>();
      tokens && current.large.empty() && !p.anchored &&
      tokens->search(p.program, s, pos, current.small[0], current.single))
    return;
  current = run(s, Mode::search, pos, cursor.scratch);
  // A fallback may use a large capture bank. Subsequent fast hits
  // must not inherit any slots from it.
  if (cursor.singles && current) {
    auto hit = current.view();
    current.large.clear();
    current.small[0] = hit;
    current.deferred = p.program.names.size() > 1;
  }
}

inline base::Option<size_t> Regex::bulk_count(View input) const {
  const auto& p = *plan;
  if (p.byte_plan) return p.byte_plan->find_all(input).count();
  if (p.whole_run()) return test(input);
  if (p.program.min_bytes > input.size() / 2)
    if (auto keywords = p.engine.get<detail::Keywords>())
      return keywords->contains(
          input, [&](size_t i) { return p.boundary_at(input, i); });

  if (input.size() <= 512 && p.columns) {
    return p.columns->count(input);
  }
  if (p.lines.set >= 0)
    return p.lines.count(input, [&](View line) { return p.accepts_line(line); });
  size_t total = 0;
  // These scanners consume a nonempty, fixed number of scalars.
  // Count directly from successive end positions without building Match.
  if (p.fixed_width()) {
    if (p.last_ascii >= 0 && !p.pair_width && !p.mask && !p.word_literal)
      return detail::count_fixed(input, p.program.length, [&](size_t pos) {
        return p.suffix(input, pos);
      });
    return detail::count_spans(input, p.program.min_bytes, [&](size_t pos) {
      return p.fixed_span(input, pos);
    });
  }
  if (p.words.minimum) {
    p.words.each(input, 0, [&](size_t, size_t) {
      ++total;
      return false;
    });
    return total;
  }
  if (p.run.set >= 0 && p.run.minimum == 1 && p.run.groups.empty()) {
    const auto& set = p.alphabet.sets[p.run.set];
    if (p.run.maximum == View::npos) return p.run.count_runs(set, input);
    if (p.run.maximum == 1) return p.run.count_scalars(set, input);
  }
  if (p.prefix && p.prefix->batch && !p.program.names.captures() &&
      input.size() > 512 &&
      ((p.program.code[p.program.entry].op == detail::Op::begin &&
        p.program.code[p.program.entry].a) ||
       (!p.prefix->literal.empty() &&
        __builtin_memchr(input.data() + 1, p.prefix->literal.front(), 128)))) {
    auto& batch = *p.prefix->batch;
    batch.once.run([&] {
      auto literal = base::Span<const int>(p.prefix->literal);
      if (p.prefix->count || (!literal.empty() && literal.front() >= 128))
        literal = {};
      batch.build(p.program, p.alphabet, literal);
    });
    if (batch.tail) return batch.count(p.alphabet, input);
  }
  // Small, non-ASCII batches can decode once into a bounded scratch array.
  // Long inputs and ASCII blocks use the streaming scanner below.
  if (p.singles && input.size() <= 256 &&
      (input.size() < 32 || !detail::FixedMask::ascii_block(input.data()))) {
    if (!p.singles->counter.reused()) return {};
    auto& single = *p.singles;
    single.once.run([&] { single.build(p.program, p.alphabet); });
    if (single.ids.empty()) return {};
    char symbols[256];
    size_t count = 0, i = 0;
#if defined(REXC_DETAIL_NEON)
    // Overlap two independent page lookups on ARM. With eight bytes
    // left both decoders can use their four-byte path. The smaller
    // single-scalar loop below is faster on x86-64.
    while (input.size() - i >= 8) {
      int a = utf8::impl::read(input, i);
      int b = utf8::impl::read(input, i);
      if (a < 0 || b < 0) return {};
      symbols[count++] = char(single.ids[a]);
      symbols[count++] = char(single.ids[b]);
    }
#endif
    while (i < input.size()) {
      int c = utf8::impl::read(input, i);
      if (c < 0) return {};
      symbols[count++] = char(single.ids[c]);
    }
    return single.counter.count(p.program, View(symbols, count),
                                single.accepts());
  }
  // On ASCII input scalar boundaries and word assertions coincide with
  // byte semantics. Never share these transitions with encoded scalar IDs.
  if (p.ascii_counter && input.size() <= 256 && p.ascii_counter->reused() &&
      detail::FixedMask::ascii_only(input))
    return p.ascii_counter->count(p.program, input, [&](int id, int c) {
      return p.alphabet.sets[id].ascii.has(c);
    });
  // The single-scalar classifier guarantees progress and has no assertions.
  // Consume proven batches without materializing individual matches.
  auto singles = p.single_scanner(input, true);
  if (!singles) {
    if (input.size() >= 128 && !p.anchored && !p.alphabet.mixed &&
        p.program.names.size() == 1 && p.run.set < 0 && !p.columns &&
        !p.interior && !p.choices && p.engine.empty())
      return p.rows.count(p.program, input, p.alphabet);
    return {};
  }
  return singles->counter.count_symbols(
      p.program, input.size(), singles->accepts(),
      [&](size_t& at) {
        int c = utf8::impl::scalar(input, at);
        return c < 0 ? -1 : int(singles->ids[c]);
      },
      [&](size_t& pos, size_t& hits) {
        auto batch = singles->scan<true>(input, pos);
        hits += batch.count;
        pos = batch.end;
        return batch.count != 0;
      });
}

using Result = detail::CompileResult<Regex>;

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

}  // namespace rexc::unicode

namespace rexc {

[[gnu::always_inline]] inline bool detail::RangeCursor<unicode::Regex>::drain(
    base::Option<unicode::Match>& current) {
  if (anchored) {
    current.reset();
    return true;
  }
  if (!ascii_remaining) return false;
  --ascii_remaining;
  current->small[0] = View(current->small[0]->data() + 1, 1);
  return true;
}

using unicode::Captures;
using unicode::compile;
using unicode::Match;
using unicode::Regex;
using unicode::Result;

}  // namespace rexc

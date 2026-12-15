#pragma once
#include "detail/api/capture_slots.hh"
#include "detail/unicode/scalar_plan.hh"

namespace rexc::unicode {

class Regex;
class Match;

}  // namespace rexc::unicode

namespace rexc::detail {

template <>
struct RangeCursor<unicode::Regex> {
  std::vector<size_t> scratch;
  unicode::impl::ScalarColumns::Cursor projection;
  const unicode::impl::ScalarSingle* singles = nullptr;
  size_t ascii_remaining = 0;
  bool ascii_words = false, columns = false, excluded = false, tags = false;

  bool drain(std::optional<unicode::Match>& current);
};

}  // namespace rexc::detail

namespace rexc::unicode {

class Match : private detail::CaptureSlots {
  friend struct detail::RangeCursor<Regex>;
  friend class Regex;
  std::shared_ptr<const impl::Plan> plan;
  Match resolve() const;
  std::string_view subject;
  std::array<unsigned char, 32> offsets{};

 public:
  detail::Capture operator[](std::size_t i) const {
    if (!plan || i >= plan->program.names.size()) return {};
    if (i && deferred) return resolve()[i];
    if (i && !subject.empty()) {
      auto a = offsets[2 * i], b = offsets[2 * i + 1];
      if (b == 255 || a > b) return {};
      return std::string_view(subject.data() + a, b - a);
    }
    if (single && i) return alternative(i);
    return slot(i);
  }

  detail::Capture operator[](std::string_view name) const {
    if (!plan) return {};
    return (*this)[detail::lookup(plan->source, plan->program.names, name)];
  }

  explicit operator bool() const { return bool((*this)[0]); }

  std::string_view view() const {
    return (*this)[0].value_or(std::string_view{});
  }
};

class Captures {
  friend class Regex;
  std::vector<std::size_t> scratch;
};

class Regex {
  friend class Match;
  friend struct detail::Diagnostics;

  explicit Regex(std::shared_ptr<const impl::Plan> p) : plan(std::move(p)) {}

  using View = std::string_view;
  using Mode = detail::Mode;
  using Scratch = std::vector<std::size_t>;
  std::shared_ptr<const impl::Plan> plan;

  Match search_at(View s, size_t pos, Scratch& scratch) const {
    if (!plan->possible(s)) return {};
    return run(s, Mode::search, plan->start_offset(s, pos), scratch);
  }

  Match run(View s, Mode mode, std::size_t pos, Scratch& scratch) const {
    Match m;
    if (pos > s.size() || s.size() > plan->max_width ||
        s.size() - pos < plan->program.min_bytes)
      return m;
    if (plan->byte_plan) {
      auto& re = *plan->byte_plan;
      auto hit = mode == Mode::full     ? re.match(s)
                 : mode == Mode::prefix ? re.prefix(s)
                                        : re.search(s, pos);
      if (hit) {
        m.plan = plan;
        m.small[0] = hit.view();
      }
      return m;
    }
    const auto& p = plan->program;
    if (p.code.size() == 1 && plan->run.set >= 0 && mode != Mode::search) {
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
    if (mode == Mode::search && plan->anchored && pos) return m;
    if (plan->chain) {
      if (plan->chain->match(plan->alphabet, s, mode == Mode::full,
                             m.small.data()))
        m.plan = plan;
      return m;
    }
    if (mode == Mode::search && plan->padded.words) {
      if (plan->padded.search(plan->alphabet, s, pos, m.small.data(),
                              [&](size_t i) {
                                impl::Cursor cursor{plan->alphabet};
                                cursor.read(s, i);
                                return cursor.boundary(s, i);
                              }))
        m.plan = plan;
      return m;
    }
    if (mode == Mode::search && plan->prefix) {
      pos = plan->prefix->start(plan->alphabet, s, pos);
      if (pos == View::npos) return m;
    }
    const bool use_pairs =
        mode == Mode::search && plan->pairs >= 0 && s.size() - pos >= 256;
    if (mode == Mode::search && !use_pairs &&
        !plan->prefilter.required.possible(s, pos))
      return m;
    if (auto ordered = plan->engine.get<detail::OrderedScan>();
        mode == Mode::search && ordered && !use_pairs) {
      auto out = m.prepare(p.names.size());
      if (ordered->search<true>(p, s, pos, out)) {
        if (out[0]) m.plan = plan;
        return m;
      }
    }
    if (mode == Mode::search && plan->anchored) mode = Mode::prefix;
    m.plan = plan;
    if (mode == Mode::search && plan->words.minimum) {
      plan->words.each(s, pos, [&](size_t at, size_t len) {
        m.small[0] = s.substr(at, len);
        return true;
      });
      return m;
    }
    if (mode == Mode::search && plan->choices) {
      m.small[0] = plan->choices->search(p, plan->alphabet, s, pos);
      return m;
    }
    if (mode == Mode::search && plan->mask) {
      m.small[0] = plan->mask->search(plan->alphabet, s, pos);
      return m;
    }
    if (auto tokens = plan->engine.get<detail::TokenDfa>();
        mode == Mode::search && tokens) {
      if (tokens->search(p, s, pos, m.small[0], m.single)) return m;
      m.single = 0;
    }
    if (mode == Mode::search && plan->interior) {
      m.small[0] = plan->interior->search(
          plan->alphabet.sets[plan->interior->body], s, pos);
      return m;
    }
    if (auto keywords = plan->engine.get<detail::Keywords>();
        mode == Mode::search && keywords) {
      m.small[0] = keywords->search(s, pos, m.single, [&](size_t i) {
        impl::Cursor cursor{plan->alphabet};
        cursor.read(s, i);
        return cursor.boundary(s, i);
      });
      return m;
    }
    if (mode == Mode::search && plan->pair_width) {
      m.small[0] = plan->fixed(s, pos);
      return m;
    }
    if (mode == Mode::search && (plan->run.set >= 0 || plan->last_ascii >= 0)) {
      m.small[0] = plan->run.set >= 0
                       ? plan->run.search(plan->alphabet.sets[plan->run.set], s,
                                          pos, m.single)
                       : plan->suffix(s, pos);
      return m;
    }
    auto out = m.prepare(p.names.size());
    if (plan->alphabet.mixed)
      detail::LargePlan::threads(p, s, mode, pos, out, scratch,
                                 impl::MixedCursor{{plan->alphabet}});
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
  friend detail::CompileResult<R> detail::compile_pattern(std::string_view,
                                                          Options...);

  explicit Regex(View pattern) : plan(std::make_shared<impl::Plan>(pattern)) {}

  Regex(View pattern, detail::NoJit)
      : plan(std::make_shared<impl::Plan>(pattern, false)) {}

 public:
  std::size_t capture_count() const { return plan->program.names.size() - 1; }

  JitStatus jit_status() const {
    if (!plan->allow_jit) return JitStatus::disabled;
    return plan->byte_plan ? plan->byte_plan->jit_status()
                           : JitStatus::unsupported;
  }

  Match match(View s) const {
    Scratch scratch;
    return run(s, Mode::full, 0, scratch);
  }

  bool test(View s) const {
    if (plan->byte_plan) return plan->byte_plan->test(s);
    return bool(match(s));
  }

  bool operator()(View s) const { return test(s); }

  Match prefix(View s) const {
    Scratch scratch;
    return run(s, Mode::prefix, 0, scratch);
  }

  Match search(View s, std::size_t pos = 0) const {
    Scratch scratch;
    return search_at(s, pos, scratch);
  }

  Match search(View s, Captures& caps) const {
    return search_at(s, 0, caps.scratch);
  }

  bool contains(View s) const {
    if (plan->byte_plan) return plan->byte_plan->contains(s);
    if (!plan->possible(s)) return false;
    if (plan->words.minimum) {
      bool found = false;
      plan->words.each(s, 0, [&](size_t, size_t) { return found = true; });
      return found;
    }
    Scratch scratch;
    return bool(run(s, Mode::search, plan->start_offset(s, 0), scratch));
  }

  using Range = detail::Range<Regex>;
  Range find_all(View s) const;

 private:
  friend struct detail::Range<Regex>;
  using Cursor = detail::RangeCursor<Regex>;
  Match first(View s, Cursor& cursor) const;
  void advance(View s, size_t pos, Match& current, Cursor& cursor) const;
  std::optional<size_t> bulk_count(View input) const;
};

// Scalar projection rejects assertions, and the single-scalar plan
// only admits byte predicates, saves and ordered alternatives. Both
// can replay on the winning interval without losing surrounding context.
inline Match Match::resolve() const { return Regex(plan).match(view()); }

inline Regex::Range Regex::find_all(View input) const { return {*this, input}; }

inline Match Regex::first(View s, Cursor& cursor) const {
  const auto& p = *plan;
  if (!p.possible(s) || (p.chain && p.chain->rejects_prefix(s)) ||
      !p.prefilter.required.possible(s, 0))
    return {};
  // Anchored chains have only one candidate and no iterator-local state.
  if (p.chain) return run(s, Mode::search, p.start_offset(s, 0), cursor.scratch);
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
    current = {};
    return;
  }
  pos = p.start_offset(s, pos);
  if (cursor.ascii_words) {
    current.small[0] = detail::WordRuns::next(s, pos, p.words.minimum);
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
  if (cursor.tags) {
    if (p.tags->search(p.program, s, pos, current.small[0],
                       current.offsets.data()))
      return;
    cursor.tags = false;
  }
  if (p.word_alts) {
    current.small[0] = p.word_alts->next(p.alphabet, s, pos, current.single);
    return;
  }
  if (cursor.excluded) {
    auto end = std::min(s.size(), s.find(char(p.excluded), pos));
    current.small[0] = s.substr(pos, end - pos);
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

inline std::optional<size_t> Regex::bulk_count(View input) const {
  const auto& p = *plan;
  if (p.byte_plan) return p.byte_plan->find_all(input).count();
  size_t total = 0;
  if (p.words.minimum) {
    p.words.each(input, 0, [&](size_t, size_t) {
      ++total;
      return false;
    });
    return total;
  }
  // The single-scalar classifier guarantees progress and has no assertions.
  // Consume its entire ASCII batch without materializing individual matches.
  auto singles = p.single_scanner(input);
  if (!singles) return {};
  Scratch scratch;
  size_t pos = 0;
  while ((pos = p.start_offset(input, pos)) < input.size()) {
    size_t extra = 0;
    auto stop = singles->next(input, pos, extra);
    if (stop == pos) {
      auto m = run(input, Mode::search, pos, scratch);
      if (!m) break;
      stop = detail::match_end(input, m.view());
    }
    total += 1 + extra;
    pos = stop + extra;
  }
  return total;
}

using Result = detail::CompileResult<Regex>;

[[nodiscard]] inline Result compile(std::string_view pattern) {
  return detail::compile_pattern<Regex>(pattern);
}

[[nodiscard]] inline Result compile(std::string_view pattern,
                                    detail::NoJit opt) {
  return detail::compile_pattern<Regex>(pattern, opt);
}

}  // namespace rexc::unicode

namespace rexc {

[[gnu::always_inline]] inline bool detail::RangeCursor<unicode::Regex>::drain(
    std::optional<unicode::Match>& current) {
  if (!ascii_remaining) return false;
  --ascii_remaining;
  *current->small[0] = View(current->small[0]->data() + 1, 1);
  return true;
}

using unicode::Captures;
using unicode::compile;
using unicode::Match;
using unicode::Regex;
using unicode::Result;

}  // namespace rexc

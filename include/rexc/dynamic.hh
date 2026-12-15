#pragma once
#include "detail/scalar_plan.hh"

namespace rexc::unicode {

class Match {
  friend class Regex;
  std::shared_ptr<const impl::Plan> plan;
  std::array<detail::Capture, 9> small{};
  bool deferred = false;
  Match resolve() const;
  std::string_view subject;
  std::array<unsigned char, 32> offsets{};
  std::size_t single = 0;
  std::vector<detail::Capture> large;

 public:
  // Count participating captures, including the whole match. Empty
  // captures participate, while an untaken branch contributes nothing.
  size_t participating_count() const {
    if (!plan || (!small[0] && large.empty())) return 0;
    if (deferred) return resolve().participating_count();
    if (!subject.empty()) {
      size_t count = 1;
      for (size_t i = 3; i < 32; i += 2) count += offsets[i] != 255;
      return count;
    }
    if (single) return 1 + (single < plan->program.names.size());
    if (!large.empty())
      return std::count_if(large.begin(), large.end(),
                           [](auto& v) { return bool(v); });
    size_t count = 1;
    for (size_t i = 1; i < std::min(small.size(), plan->program.names.size());
         ++i)
      count += small[i].has_value();
    return count;
  }

  detail::Capture operator[](std::size_t i) const {
    if (!plan || i >= plan->program.names.size()) return {};
    if (i && deferred) return resolve()[i];
    if (i && !subject.empty()) {
      auto a = offsets[2 * i], b = offsets[2 * i + 1];
      if (b == 255 || a > b) return {};
      return std::string_view(subject.data() + a, b - a);
    }
    if (single && i) return i == single ? small[0] : detail::Capture{};
    if (large.empty()) return i < small.size() ? small[i] : detail::Capture{};
    return large[i];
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
  friend struct detail::Grep;

  explicit Regex(std::shared_ptr<const impl::Plan> p) : plan(std::move(p)) {}

  using View = std::string_view;
  using Mode = detail::Mode;
  using Scratch = std::vector<std::size_t>;
  std::shared_ptr<const impl::Plan> plan;

  Match search_at(View s, size_t pos, Scratch& scratch) const {
    if (plan->ordered && !plan->ordered->possible(s)) return {};
    if (!plan->alphabet.mixed) pos = utf8::impl::boundary(s, pos);
    return run(s, Mode::search, pos, scratch);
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
    if (mode == Mode::search && !use_pairs && !plan->required.possible(s, pos))
      return m;
    if (mode == Mode::search && plan->ordered && !use_pairs) {
      if (p.names.size() > m.small.size()) m.large.resize(p.names.size());
      auto out = m.large.empty() ? m.small.data() : m.large.data();
      if (plan->ordered->search<true>(p, s, pos, out)) {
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
    if (mode == Mode::search && plan->tokens) {
      if (plan->tokens->search(p, s, pos, m.small[0], m.single)) return m;
      m.single = 0;
    }
    if (mode == Mode::search && plan->interior) {
      m.small[0] = plan->interior->search(
          plan->alphabet.sets[plan->interior->body], s, pos);
      return m;
    }
    if (mode == Mode::search && plan->keywords) {
      m.small[0] = plan->keywords->search(s, pos, m.single, [&](size_t i) {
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
    if (p.names.size() > m.small.size()) m.large.resize(p.names.size());
    auto out = m.large.empty() ? m.small.data() : m.large.data();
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

 public:
  explicit Regex(View pattern, Backend backend = Backend::automatic)
      : plan(std::make_shared<impl::Plan>(pattern, backend)) {}

  std::size_t capture_count() const { return plan->program.names.size() - 1; }

  JitStatus jit_status() const {
    if (plan->backend == Backend::no_jit) return JitStatus::disabled;
    return plan->byte_plan ? plan->byte_plan->jit_status()
                           : JitStatus::unsupported;
  }

  size_t code_size() const {
    return plan->byte_plan ? plan->byte_plan->code_size() : 0;
  }

  bool jit_enabled() const { return code_size() != 0; }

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
    if (s.size() < plan->program.min_bytes ||
        (plan->ordered && !plan->ordered->possible(s)) ||
        !plan->required.possible(s, 0))
      return false;
    if (plan->words.minimum) {
      bool found = false;
      plan->words.each(s, 0, [&](size_t, size_t) { return found = true; });
      return found;
    }
    Scratch scratch;
    return bool(run(s, Mode::search,
                    plan->alphabet.mixed ? 0 : utf8::impl::boundary(s, 0),
                    scratch));
  }

  struct Range;
  Range find_all(View s) const;
};

// Scalar projection rejects assertions, and the single-scalar plan
// only admits byte predicates, saves and ordered alternatives. Both
// can replay on the winning interval without losing surrounding context.
inline Match Match::resolve() const { return Regex(plan).match(view()); }

struct Regex::Range {
 private:
  friend class Regex;

  Range(const Regex& regex, View s) : re(regex), input(s) {}

  Regex re;
  View input;

 public:
  struct Iterator {
    using value_type = Match;
    using difference_type = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;

   private:
    const Range* range;
    Scratch scratch;
    Match current;
    friend struct Range;
    impl::ScalarColumns::Cursor projection;
    size_t ascii_remaining = 0;
    bool ascii_words = false;
    bool columns = false, singles = false, excluded = false, tags = false;

    void next(size_t pos) {
      auto s = range->input;
      auto& re = range->re;
      auto& p = *re.plan;
      if (ascii_words) {
        current.small[0] = detail::WordRuns::next(s, pos, p.words.minimum);
        return;
      }
      if (columns) {
        detail::Capture span;
        if (p.columns->next(s, projection, span)) {
          current.small[0] = span;
          current.deferred = p.program.names.size() > 1;
          return;
        }
        columns = false;
      }
      if (tags) {
        if (p.tags->search(p.program, s, pos, current.small[0],
                           current.offsets.data()))
          return;
        tags = false;
      }
      if (p.word_alts) {
        current.small[0] = p.word_alts->next(p.alphabet, s, pos, current.single);
        return;
      }
      if (excluded) {
        auto end = std::min(s.size(), s.find(char(p.excluded), pos));
        current.small[0] = s.substr(pos, end - pos);
        return;
      }
      if (singles && pos < s.size()) {
        auto end = p.singles->next(s, pos, ascii_remaining);
        if (end != pos) {
          current.small[0] = s.substr(pos, end - pos);
          current.deferred = p.program.names.size() > 1;
          return;
        }
      }
      current = re.run(s, Mode::search, pos, scratch);
      // A fallback may use a large capture bank. Subsequent fast hits
      // must not inherit any slots from it.
      if (singles && current) {
        auto hit = current.view();
        current.large.clear();
        current.small[0] = hit;
        current.deferred = p.program.names.size() > 1;
      }
    }

   public:
    explicit Iterator(const Range* r) : range(r) {
      auto s = r->input;
      auto& p = *r->re.plan;
      if (s.size() < p.program.min_bytes || s.size() > p.max_width ||
          (p.chain && p.chain->rejects_prefix(s)) ||
          (p.ordered && !p.ordered->possible(s)) || !p.required.possible(s, 0))
        return;
      current.plan = r->re.plan;
      if (p.singles && s.size() >= 4096) {
        std::call_once(p.singles->once,
                       [&] { p.singles->build(p.program, p.alphabet); });
        singles = !p.singles->ids.empty();
      }
      ascii_words = p.words.ascii_only(s);
      columns = p.columns && p.columns->project(s, projection);
      excluded =
          p.excluded >= 0 && p.program.names.size() == 1 && impl::valid_text(s);
      tags = !singles && !columns && !p.word_alts && p.tags &&
             p.tags->eligible(s) && p.tags->prepare(p.program, *p.ordered);
      if (tags) current.subject = s;
      next(p.alphabet.mixed ? 0 : utf8::impl::boundary(s, 0));
    }

    const Match& operator*() const { return current; }

    bool operator==(std::default_sentinel_t) const {
      return !ascii_remaining && !current;
    }

    [[gnu::always_inline]] Iterator& operator++() {
      if (ascii_remaining) {
        --ascii_remaining;
        *current.small[0] = View(current.small[0]->data() + 1, 1);
      } else {
        refill();
      }
      return *this;
    }

    void operator++(int) { ++*this; }

   private:
    void refill() {
      auto s = range->input, v = current.view();
      auto end = s.empty() ? 0 : std::size_t(v.data() - s.data()) + v.size();
      if ((v.empty() && end == s.size()) || range->re.plan->anchored)
        current = {};
      else
        next(range->re.plan->alphabet.mixed
                 ? end + v.empty()
                 : utf8::impl::boundary(s, end + v.empty()));
    }
  };

  [[nodiscard]] size_t count() const {
    auto& p = *re.plan;
    if (p.byte_plan) return p.byte_plan->find_all(input).count();
    size_t total = 0;
    if (p.words.minimum) {
      p.words.each(input, 0, [&](size_t, size_t) {
        ++total;
        return false;
      });
      return total;
    }
    auto it = begin();
    if (!it.singles) {
      for (; it != end(); ++it) ++total;
      return total;
    }
    // The same scalar classifier drives iteration and counting. Only
    // uncertain positions need the ordered matcher and its captures.
    if (!it.current) return 0;
    auto first = it.current.view();
    size_t pos =
        size_t(first.data() - input.data()) + first.size() + it.ascii_remaining;
    total = 1 + it.ascii_remaining;
    while ((pos = utf8::impl::boundary(input, pos)) < input.size()) {
      size_t extra = 0;
      auto stop = p.singles->next(input, pos, extra);
      if (stop == pos) {
        auto m = re.run(input, Mode::search, pos, it.scratch);
        if (!m) break;
        auto v = m.view();
        stop = size_t(v.data() - input.data()) + v.size();
      }
      total += 1 + extra;
      pos = stop + extra;
    }
    return total;
  }

  Iterator begin() const { return Iterator(this); }

  std::default_sentinel_t end() const { return {}; }
};

inline Regex::Range Regex::find_all(View input) const { return {*this, input}; }

using Result = detail::CompileResult<Regex>;

[[nodiscard]] inline Result compile(std::string_view pattern,
                                    Backend backend = Backend::automatic) {
  try {
    return Result{Regex(pattern, backend)};
  } catch (Error e) {
    return Result{e};
  }
}

}  // namespace rexc::unicode

namespace rexc {

using unicode::Captures;
using unicode::compile;
using unicode::Match;
using unicode::Regex;
using unicode::Result;

}  // namespace rexc

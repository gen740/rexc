#pragma once
#include "detail/base/util.hh"
#include "detail/engine/static_loop.hh"
#include "detail/unicode/scalar_gap.hh"
#include "detail/unicode/scalar_keywords.hh"
#include "detail/unicode/scalar_literal.hh"
#include "detail/unicode/static_dfa.hh"
#include "detail/unicode/static_sequence.hh"

namespace rexc::unicode {

template <Literal P>
class StaticRegex : public detail::BufferInput<StaticRegex<P>> {
  using View = detail::View;
  using Mode = detail::Mode;
  static constexpr auto& g = impl::graph<P>;
  static constexpr size_t stride = 2 * g.names.size();
  static constexpr size_t slots =
      detail::ThreadMachine::storage_words(g.code.size(), g.lanes, stride);
  static_assert(slots <= 65536, "static Unicode scratch exceeds 65536 words");

 public:
  using detail::BufferInput<StaticRegex>::match;
  using detail::BufferInput<StaticRegex>::prefix;
  using detail::BufferInput<StaticRegex>::search;
  using detail::BufferInput<StaticRegex>::test;
  using detail::BufferInput<StaticRegex>::contains;
  using detail::BufferInput<StaticRegex>::operator();
  using detail::BufferInput<StaticRegex>::find_all;

  using Match = detail::StaticMatch<P, impl::graph<P>, StaticRegex<P>>;

 private:
  static constexpr auto required = [] {
    detail::Required plan;
    if constexpr (!g.mixed && g.code.size() <= detail::limit &&
                  (g.names.size() > 1 ||
                   g.code[g.entry].op == detail::Op::begin)) {
      plan.build(
          g,
          [](int i) {
            auto a = g.offsets[i], b = g.offsets[i + 1];
            return a == b ? impl::Interval{-1, -1}
                          : impl::Interval{g.ranges[a].lo, g.ranges[b - 1].hi};
          },
          [](int i) { return g.ascii[i]; });
    }
    return plan;
  }();
  static constexpr auto cycle = detail::SpanPlan::cycle(g, [](int set) {
    auto r = g.intervals(set);
    if (g.mixed || r.size() != 1 || r.front().lo != r.front().hi) return ~0u;
    auto cp = r.front().lo;
    return impl::ScalarBlock::encode(cp, utf8::impl::width(cp));
  });
  static constexpr detail::UniformRepeat repeat{g};
  static constexpr impl::StaticSequence sequence{g};
  static constexpr auto word_literal = impl::ScalarLiteral::build(
      g, [](int i) { return g.intervals(i); },
      [](int cp) { return impl::contains(impl::word_ranges, cp); });

  static constexpr detail::Capture repeated(View s, size_t pos, Mode mode) {
    if (repeat.begin && pos) return {};
    const bool single = repeat.begin || mode != Mode::search;
    size_t first = pos, count = 0;
    while (pos < s.size() && s.size() - pos >= repeat.width - count) {
      auto before = pos;
      int c = utf8::impl::scalar(s, pos);
      if (!impl::ScalarCursor<P>{pos, c}.accepts(repeat.id)) {
        if (single) return {};
        if (c < 0) pos = before + 1;
        first = pos;
        count = 0;
        continue;
      }
      ++count;
      if constexpr (repeat.width >= 8) {
        size_t step = pos - before, copies = 1;
        while (step <= s.size() - pos && copies <= repeat.width - count &&
               s.substr(before, step) == s.substr(pos, step)) {
          pos += step;
          count += copies;
          if (step < 32) {
            step *= 2;
            copies *= 2;
          }
        }
      }
      if (count == repeat.width) {
        if ((repeat.end || mode == Mode::full) && pos != s.size()) return {};
        return s.substr(first, pos - first);
      }
    }
    return {};
  }

  static constexpr bool fixed = [] {
    if (g.mixed || g.names.size() != 1 || !g.minimum || g.minimum > 128)
      return false;
    for (int pc = g.entry; pc; pc = g.code[pc].b)
      if (g.code[pc].op != detail::Op::byte) return false;
    return true;
  }();
  static constexpr auto gap = impl::ScalarGap::inspect(
      g, g.mixed, [](int id) { return g.intervals(id); });
  static constexpr auto padding = impl::KeywordPadding::inspect(
      g, g.mixed,
      [](int id) { return impl::disjoint(g.intervals(id), impl::word_ranges); });
  static constexpr detail::Keywords::Frozen keywords{
      g,
      [](int id) {
        if (g.mixed || g.offsets[id] == g.offsets[id + 1] ||
            g.ranges[g.offsets[id + 1] - 1].hi >= 128)
          return detail::Bits{};
        return g.ascii[id];
      },
      padding.entry, padding.exit};

  using Bounds =
      base::Array<size_t, g.names.size() == 1 ? 0 : sequence.count + 1>;

  template <size_t Offset = 0, bool Blocks = true, size_t... I>
  static bool consume(View s, size_t& pos, Bounds& bounds, base::Indices<I...>) {
    return ([&] {
      constexpr auto r = sequence.runs[I + Offset];
      if (!impl::StaticRun<P, r.set>::template consume<r.min, r.max, Blocks>(
              s, pos))
        return false;
      if constexpr (g.names.size() > 1) bounds[I + Offset + 1] = pos;
      return true;
    }() && ...);
  }

  static constexpr bool separated =
      sequence.complete && sequence.count > 1 && sequence.separated &&
      !sequence.end && !sequence.begin && sequence.optional == View::npos;

  // Each noninitial run starts immediately after a different class.
  // Two starts can never enter the same later run at different offsets.
  // On failure, restart at the end of the first run. A bounded first run
  // can start later, but only its final Max scalars can reach the suffix.
  template <bool Count, bool Repeating = false, bool Probe = false>
  static size_t scan(View s, size_t pos, Match* out, size_t period = 0) {
    constexpr auto r = sequence.runs[0];
    using First = impl::StaticRun<P, r.set>;
    size_t total = 0;
    size_t seen = 0;
    while (pos < s.size()) {
      if constexpr (Repeating) {
        // Between attempts there are no live tags. A return to the
        // same byte phase repeats the same decisions, provided all
        // suffix probes (including UTF-8 lookahead) are still available.
        if (period && pos && pos % period == 0) {
          period = 0;
          auto bytes = detail::repeated_bytes(s, pos);
          auto extra = base::max(pos, seen) - pos + 4;
          if (bytes >= pos && bytes - pos >= extra) {
            auto copies = (bytes - extra) / pos;
            total *= copies;
            pos *= copies;
          }
        }
      }
      if constexpr (sequence.lines && r.max != 1) {
        if (pos && s[pos - 1] != '\n') {
          pos = s.find('\n', pos);
          if (pos == View::npos || ++pos == s.size()) break;
        }
      }
      auto start = pos;
      if constexpr (r.max == 1) {
        constexpr auto spans = First::spans;
        if constexpr (spans.size() == 1 && spans[0].lo == spans[0].hi &&
                      spans[0].hi < 128) {
          start = s.find(char(spans[0].lo), pos);
          if (start == View::npos) break;
          pos = start + 1;
        } else if (!First::has(utf8::impl::read(s, pos)))
          continue;
        if constexpr (sequence.lines)
          if (start && s[start - 1] != '\n') continue;
      } else if (!First::template consume<
                     r.min, sequence.lines ? r.max : View::npos, false>(s, pos))
        continue;
      auto at = pos;
      Bounds bounds;
      if constexpr (g.names.size() > 1) bounds[1] = pos;
      bool hit = consume<1, false>(s, at, bounds,
                                   base::MakeIndices<sequence.count - 1>{});
      if constexpr (Repeating) seen = base::max(seen, at);
      // A bounded probe cannot distinguish a truncated scalar or
      // incomplete greedy run from the actual end of the input.
      if constexpr (Probe)
        if (s.size() - at < 4) return 0;
      if (!hit || (sequence.line_end && at < s.size() && s[at] != '\n'))
        continue;
      if constexpr (Count) {
        ++total;
        pos = at;
      } else {
        if constexpr (r.max != 1 && r.max != View::npos) {
          size_t back = pos;
          for (size_t i = 0; i < r.max && back > start; ++i)
            back = utf8::impl::previous(s, back, start).start;
          start = back;
        }
        if constexpr (g.names.size() > 1) bounds[0] = start;
        assign(*out, s, start, at, bounds);
        return 1;
      }
    }
    return total;
  }

  static void assign(Match& m, View s, size_t pos, size_t at,
                     const Bounds& bounds) {
    m.values[0] = s.substr(pos, at - pos);
    if constexpr (g.names.size() > 1) {
      for (size_t i = 1; i < g.names.size(); ++i) {
        auto a = bounds[sequence.cuts[i * 2]],
             b = bounds[sequence.cuts[i * 2 + 1]];
        m.values[i] = s.substr(a, b - a);
      }
    }
  }

  static constexpr Match run(View s, Mode mode, size_t pos) {
    Match m;
    if (pos > s.size() || s.size() - pos < g.minimum) return m;
    if constexpr (gap.groups) {
      if (pos) return m;
      if (!__builtin_is_constant_evaluated()) {
        gap.match(s, m.values.data(),
                  [](int id, int cp) { return g.accepts(id, cp); });
        return m;
      }
    }
    if constexpr (!g.mixed && repeat.id >= 0 && repeat.width >= 2) {
      m.values[0] = repeated(s, pos, mode);
      return m;
    }
    if (mode == Mode::search) {
      if constexpr (!g.mixed && word_literal.width) {
        if (!__builtin_is_constant_evaluated()) {
          m.values[0] = word_literal.search(s, pos, [](int c) {
            return c < 128 ? c >= 0 && detail::word(c)
                           : impl::contains(impl::word_ranges, c);
          });
          return m;
        }
      }
      if constexpr (separated && !sequence.width && !sequence.lines) {
        if (!__builtin_is_constant_evaluated() && s.size() - pos >= 128) {
          if (scan<false, false, true>(s.substr(0, pos + 48), pos, &m)) return m;
          if (!pos && s.size() >= 512)
            if (auto period = detail::prefix_period(s, 128)) {
              scan<false, true>(s, 0, &m, period);
              return m;
            }
        }
      }
      if constexpr ((sequence.count || sequence.starts.a >= 0) &&
                    !keywords.count && (sequence.width || !fixed))
        if (!__builtin_is_constant_evaluated()) {
          pos = sequence.candidate(g, s, pos);
          if (pos == View::npos) return m;
        }
      if constexpr (required.byte >= 0)
        if (!__builtin_is_constant_evaluated() && !required.possible(s, pos))
          return m;
      if constexpr (keywords.count) {
        size_t group = 0;
        m.values[0] = keywords.search(s, pos, group, [&](size_t i) {
          impl::ScalarCursor<P> cursor;
          cursor.read(s, i);
          return cursor.boundary(s, i);
        });
        if constexpr (padding.entry >= 0) {
          if (m.values[0])
            padding.extend(s, pos, m.values.data(),
                           [](int id, int c) { return g.accepts(id, c); });
        } else if (group < m.values.size())
          m.values[group] = m.values[0];
        return m;
      } else if constexpr (fixed) {
        m.values[0] = impl::scalar_bits<P>.search(s, pos);
        return m;
      }
    }
    if constexpr (sequence.complete) {
      if (!__builtin_is_constant_evaluated()) {
        size_t at = pos;
        constexpr auto needed = base::min(sequence.count, sequence.optional);
        Bounds bounds;
        if constexpr (g.names.size() > 1) bounds[0] = pos;
        bool ok = (!sequence.lines || !pos || s[pos - 1] == '\n') &&
                  consume(s, at, bounds, base::MakeIndices<needed>{});
        if constexpr (needed < sequence.count) {
          auto extended = at;
          if (ok &&
              consume<needed>(s, extended, bounds,
                              base::MakeIndices<sequence.count - needed>{}))
            at = extended;
        }
        if (ok && (!(sequence.end || mode == Mode::full) || at == s.size()) &&
            (!sequence.line_end || at == s.size() || s[at] == '\n')) {
          assign(m, s, pos, at, bounds);
          return m;
        }
        if (mode != Mode::search || sequence.begin) return m;
        if constexpr (separated) {
          scan<false>(s, pos, &m);
          return m;
        }
      }
    }
    if constexpr (!sequence.complete && impl::can_freeze(g)) {
      if constexpr (!impl::StaticDfa<P>::table.empty()) {
        if (mode == Mode::full && !__builtin_is_constant_evaluated()) {
          if (impl::StaticDfa<P>::match(s)) m.values[0] = s;
          return m;
        }
      }
    }
    if constexpr (!sequence.complete &&
                  detail::StaticLoop<impl::graph<P>>::enabled)
      if (!__builtin_is_constant_evaluated() && s.size() - pos >= 256 &&
          detail::StaticLoop<impl::graph<P>>::run(s, mode, pos, m.values.data(),
                                                  impl::ScalarCursor<P>{}))
        return m;
    base::Array<size_t, slots> scratch;
    detail::ThreadMachine::threads(g, s, mode, pos, m.values.data(), scratch,
                                   impl::ScalarCursor<P>{});
    return m;
  }

  static constexpr base::Option<size_t> bulk_count(View s) {
    if constexpr (separated) {
      if (!__builtin_is_constant_evaluated()) {
        if constexpr (!sequence.lines && !sequence.width)
          if (auto period = detail::prefix_period(s, 128))
            return scan<true, true>(s, 0, nullptr, period);
        return scan<true>(s, 0, nullptr);
      }
    }
    if constexpr (!sequence.complete && impl::can_freeze(g)) {
      using Dfa = impl::StaticDfa<P>;
      if constexpr (Dfa::raw.countable)
        if (!__builtin_is_constant_evaluated()) return Dfa::count(s);
    }
    if constexpr (sequence.count == 1 && (sequence.complete || sequence.words) &&
                  !sequence.begin && !sequence.lines && !sequence.line_end &&
                  !sequence.end && sequence.runs[0].max == View::npos) {
      using Run = impl::StaticRun<P, sequence.runs[0].set>;
      if constexpr (!sequence.words || Run::word_subset()) {
        if (!__builtin_is_constant_evaluated())
          return Run::template count<sequence.runs[0].min, sequence.words>(s);
      }
    }
    return {};
  }
  friend struct detail::Range<StaticRegex>;

 public:
  constexpr Match match(View s) const {
    if constexpr (cycle.has_value()) {
      if (cycle->match(s)) {
        Match m;
        cycle->tags.apply(s, g.names.size(), m.values.data());
        return m;
      }
    }
    return run(s, Mode::full, 0);
  }

  constexpr Match prefix(View s) const { return run(s, Mode::prefix, 0); }

  constexpr Match search(View s, size_t i = 0) const {
    return run(s, Mode::search, g.mixed ? i : utf8::impl::boundary(s, i));
  }

  constexpr bool contains(View s) const { return bool(search(s)); }

  constexpr bool test(View s) const { return bool(match(s)); }

  constexpr bool operator()(View s) const { return test(s); }

  static constexpr size_t capture_count() { return g.names.size() - 1; }

  constexpr detail::Range<StaticRegex> find_all(View s) const {
    return {*this, s};
  }
};

template <Literal P>
inline constexpr auto regex = [] {
  using utf8::impl::CompilePath;
  // Limit the constant-evaluation work spent on literal alternatives.
  constexpr auto path = utf8::impl::compile_path(P.view(), 512);
  if constexpr (path == CompilePath::lower)
    return bytes::regex<utf8::impl::lower<P>()>;
  else if constexpr (path == CompilePath::bytes)
    return rexc::bytes::regex<P>;
  else
    return StaticRegex<P>{};
}();

}  // namespace rexc::unicode

namespace rexc {

using unicode::regex;
template <Literal P>
using StaticRegex = base::remove_cv_t<decltype(regex<P>)>;
template <Literal P>
using StaticMatch = decltype(regex<P>.match({}));

}  // namespace rexc

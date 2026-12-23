#pragma once
#include "../base/util.hh"
#include "../engine/tagged_loops.hh"
#include "../scan/scan_literal.hh"
#include "scalar_graph.hh"
#include "scalar_window.hh"

namespace rexc::unicode::impl {

// Type erase the graph dimensions in the scanner so every static
// expression in the translation unit can share the same loop.
struct FrozenAlphabet {
  const size_t* offsets;
  const Interval* ranges;
  const detail::Bits* ascii;

  FrozenAlphabet(const auto& g)
      : offsets(g.offsets.data()),
        ranges(g.ranges.data()),
        ascii(g.ascii.data()) {}

  bool accepts(int set, int cp) const {
    if (cp < 128) return cp >= 0 && ascii[set].has(cp);
    return contains({ranges + offsets[set], offsets[set + 1] - offsets[set]},
                    cp);
  }
};

// Freeze a mandatory prefix of the ordered graph. A greedy class loop
// has an unambiguous boundary only when its successor cannot consume it.
// A branch we cannot prove ends the prefix, without changing the graph.
struct StaticSequence {
  struct Run {
    int set;
    size_t min, max;
  };

  Run runs[16]{};
  size_t count = 0, pivot = 0, width = 0;
  detail::Filter filter;
  ScalarWindow window;
  detail::Starts starts;
  bool complete = false, begin = false, end = false;
  size_t optional = View::npos;
  bool words = false, separated = true, lines = false, line_end = false;
  unsigned char cuts[2 * detail::inline_slots]{};

  // In a small set of equal-width UTF-8 encodings some bytes can be
  // invariant even when the scalars differ. A differing bit 5 can be
  // masked by the folded pair scan. Full membership is checked later.
  constexpr bool fingerprint(Spans spans, size_t repetitions) {
    if (spans.size() > 4) return false;
    auto cp = spans.front().lo;
    auto len = utf8::impl::width(cp);
    if (utf8::impl::width(spans.back().hi) != len) return false;
    unsigned delta = 0;
    for (auto r : spans) {
      if (r.hi - r.lo > 4) return false;
      for (auto c = r.lo; c <= r.hi; ++c) delta |= cp ^ c;
    }
    bool first = (delta >> (6 * (len - 1))) == 0;
    bool last = !(delta & (len == 1 ? 127 : 63) & ~32u);
    if (!width && len == 1 && !last && spans.size() == 2 &&
        spans.front().lo == spans.front().hi &&
        spans.back().lo == spans.back().hi) {
      filter.add(cp, 0);
      filter.add(spans.back().lo, 0);
      width = 1;
      return false;
    }
    if (!first && !last) return false;
    for (size_t k = 0; k < repetitions; ++k) {
      if (len > 1 && first)
        filter.add(256 - (256 >> len) + (cp >> (6 * (len - 1))), width);
      width += len;
      if (last) {
        filter.fold |= (delta & 32) != 0;
        filter.add(cp < 128 ? cp : 128 | (cp & 63), width - 1);
      }
    }
    return true;
  }

  constexpr explicit StaticSequence(const auto& g) {
    using detail::Op;
    if (g.mixed || !g.minimum || g.code.size() > 128) return;
    bool exact = g.names.size() <= detail::inline_slots;
    bool barrier = false;
    bool headed = false;
    int pc = g.entry;
    if (g.code[pc].op == Op::begin) {
      lines = g.code[pc].a;
      begin = !lines;
      pc = g.code[pc].b;
    }
    // Adjacent occurrences of the same class may have distinct IDs.
    // A shared run preserves its full width, including for reverse scans.
    auto same = [&](int a, int b) {
      if (a == b) return true;
      auto x = g.intervals(a), y = g.intervals(b);
      if (x.size() != y.size()) return false;
      for (size_t j = 0; j < x.size(); ++j)
        if (x[j].lo != y[j].lo || x[j].hi != y[j].hi) return false;
      return true;
    };
    while (pc && count < base::size(runs)) {
      auto n = g.code[pc];
      if (n.op == Op::save) {
        if (exact && optional == View::npos)
          cuts[n.a] = count;
        else
          exact = false;
        barrier = true;
      } else if (n.op == Op::boundary || n.op == Op::begin) {
        if (n.op == Op::boundary && !n.a) {
          if (pc == g.entry)
            headed = true;
          else if (!n.b && headed && count == 1 && g.names.size() == 1 &&
                   optional == View::npos)
            words = true;
          else
            headed = false;
        } else
          headed = false;
        exact = false;
        barrier = true;
      } else if (n.op == Op::end && !n.b) {
        if (optional != View::npos) exact = false;
        end = !n.a;
        line_end = n.a;
      } else if (n.op == Op::byte) {
        if (!barrier && count && count != optional &&
            same(runs[count - 1].set, n.a) &&
            runs[count - 1].min == runs[count - 1].max) {
          ++runs[count - 1].min;
          ++runs[count - 1].max;
        } else {
          runs[count++] = {n.a, 1, 1};
        }
        barrier = false;
      } else if (n.op == Op::alt && count && !barrier) {
        auto inner = g.code[n.a];
        auto& prior = runs[count - 1];
        if (inner.op != Op::byte) break;
        if (!n.b && inner.b != pc && inner.b && optional == View::npos) {
          optional = count;
          pc = n.a;
          continue;
        }
        if (!same(inner.a, prior.set) || prior.max == View::npos) break;
        if (inner.b == pc)
          prior.max = View::npos;
        else if (inner.b == n.b)
          ++prior.max;
        else
          break;
      } else {
        break;
      }
      pc = n.b;
    }
    // Each reachable first predicate must be covered, including
    // alternatives entered through saves and zero-width assertions.
    if (!count && g.code.size() <= 64 && !begin) {
      auto heads =
          detail::TaggedLoops::closure(g, uint64_t{1} << g.entry, false);
      if (!(heads & 1)) {
        detail::Bits first;
        for (size_t i = 1; i < g.code.size(); ++i) {
          auto n = g.code[i];
          if (!(heads & (uint64_t{1} << i)) || n.op != Op::byte) continue;
          auto spans = g.intervals(n.a);
          if (spans.empty()) continue;
          if (spans.back().hi >= 128) return;
          for (int j = 0; j < 2; ++j) first.words[j] |= g.ascii[n.a].words[j];
        }
        starts = detail::Starts(first);
      }
    }
    complete = exact && !pc && count && optional != count;
    if (lines && count && runs[0].max != 1 && g.ascii[runs[0].set].has('\n'))
      complete = false;
    if (line_end && count && runs[count - 1].min != runs[count - 1].max &&
        g.ascii[runs[count - 1].set].has('\n'))
      complete = false;
    bool continuing = true;
    for (size_t i = 0; i < count; ++i) {
      auto r = runs[i];
      auto spans = g.intervals(r.set);
      bool overlap = i && !disjoint(g.intervals(runs[i - 1].set), spans);
      if (overlap) separated = false;
      // A fixed-width run followed by an overlapping loop still has a
      // unique forward split. A backwards scan across that loop could
      // consume the preceding run, so keep the pivot on its left.
      bool unique = !overlap || runs[i - 1].min == runs[i - 1].max;
      if (unique && overlap && r.min != r.max) continuing = false;
      if (!unique) complete = false;
      // For one leading class the earliest left edge is still a safe
      // search lower bound when the literal can also belong to it.
      if (spans.empty() || (!unique && !(i == 1 && !width && spans.size() == 1 &&
                                         spans.front().lo == spans.front().hi &&
                                         r.min == r.max))) {
        count = i;
        complete = false;
        break;
      }
      if (i >= optional) continue;
      if (continuing) {
        if (!width) pivot = i;
        bool add = fingerprint(spans, r.min);
        if (width && (!add || r.min != r.max)) continuing = false;
      }
    }
    // The first lead usually says little more than which script we
    // are in. The low bits of two distinct scalars are more selective.
    if (filter.byte >= 194 && filter.middle >= 128 && filter.middle < 192 &&
        filter.gap >= 2) {
      filter.byte = filter.middle;
      filter.middle = -1;
      ++filter.offset;
      --filter.gap;
    }
    if (filter.fold) {
      filter.byte |= 32;
      if (filter.second < 0) filter.second = filter.byte;
      filter.second |= 32;
    }
    if (count && !width) {
      pivot = separated ? base::min(optional, count) - 1 : 0;
      auto weight = [&](size_t i) {
        auto& b = g.ascii[runs[i].set];
        return base::popcount(b.words[0]) + base::popcount(b.words[1]);
      };
      if (runs[pivot].min == 1 && weight(0) < weight(pivot) &&
          (runs[0].max == 1 || g.intervals(runs[0].set).size() <= 8))
        pivot = 0;
    }
    if (count && (!width || (width == 1 && pivot)) && !begin)
      window.build(g.intervals(runs[pivot].set),
                   pivot ? g.intervals(runs[pivot - 1].set) : Spans{});
  }

  size_t rewind(const FrozenAlphabet& g, View s, size_t start, size_t at) const {
    for (size_t i = pivot; i;) {
      auto r = runs[--i];
      size_t n = 0;
      while (at > start && n < r.max) {
        auto prev = utf8::impl::previous(s, at, start);
        if (!g.accepts(r.set, prev.value)) break;
        at = prev.start;
        ++n;
      }
      if (n < r.min) return View::npos;
    }
    return at;
  }

  bool fingerprint_matches(const FrozenAlphabet& g, View s, size_t at) const {
    auto end = at + width;
    for (size_t i = pivot; at < end; ++i) {
      auto r = runs[i];
      for (size_t j = 0; j < r.min; ++j)
        if (!g.accepts(r.set, utf8::impl::read(s, at))) return false;
    }
    return true;
  }

  [[gnu::noinline]] size_t candidate(const FrozenAlphabet& g, View s,
                                     size_t start) const {
    if (starts.a >= 0) return starts.next(s, start);
    if (begin) return start ? View::npos : start;
    size_t i = start + (pivot != 0);
    if (width) {
      if (s.size() - i < width) return View::npos;
      auto last = s.size() - width;
      bool frequent = false;
      for (; i <= last; ++i) {
        size_t before = i;
        if (frequent) {
          detail::Starts bytes;
          bytes.a = filter.byte;
          bytes.b = filter.second;
          i = bytes.next_with(s, i, s.size(), window.prior, -1);
        } else
          i = filter.second < 0
                  ? detail::sparse_byte(s, i + filter.offset, char(filter.byte))
                  : filter.next(s, i, last);
        if (i == View::npos) return i;
        if (filter.second < 0) i -= filter.offset;
        if (i > last) break;
        if (width == 1 && pivot && !frequent) {
          frequent = !filter.fold && i - before < 256;
          if (!window.prior.has(static_cast<unsigned char>(s[i - 1]))) continue;
        }
        if (width > 2 && !fingerprint_matches(g, s, i)) continue;
        auto hit = rewind(g, s, start, i);
        if (hit != View::npos) return hit;
      }
      return View::npos;
    }
    if (s.size() - i < 128) return start;
    auto r = runs[pivot];
    for (; s.size() - i >= 32; i += 27) {
      auto mask = window.candidates(s.data() + i, pivot != 0, r.min >= 2);
      for (; mask; mask &= mask - 1) {
        size_t at = i + base::countr_zero(mask), next = at;
        if (!g.accepts(r.set, utf8::impl::read(s, next))) continue;
        if (r.min >= 2 && !g.accepts(r.set, utf8::impl::read(s, next))) continue;
        auto hit = rewind(g, s, start, at);
        if (hit != View::npos) return hit;
      }
    }
    for (; i < s.size(); ++i) {
      auto next = i;
      if (!g.accepts(r.set, utf8::impl::read(s, next))) continue;
      auto hit = rewind(g, s, start, i);
      if (hit != View::npos) return hit;
    }
    return View::npos;
  }
};

}  // namespace rexc::unicode::impl

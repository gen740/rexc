#pragma once
#include "../base/atomic.hh"
#include "../base/storage.hh"
#include "../scan/scan_literal.hh"
#include "scalar_chain.hh"
#include "scalar_rows.hh"
#include "scalar_window.hh"

namespace rexc::unicode::impl {

// Count candidates whose leading literal and deterministic continuation
// prove every match without creating capture values or new search threads.
struct ScalarBatch {
  base::Once once;
  base::Box<ScalarChain> tail;
  base::Vec<ScalarIndex> indexes;
  base::Text key;
  bool lines = false;
  uint64_t mask = 0, value = 0;

  // With a nonempty key, deterministic() also proves that no loop
  // can swallow another key. For counting, the minimum of a terminal
  // loop is then sufficient. Line-only searches need the true end.
  // Fuse the last iteration of a greedy run and the next mandatory
  // predicate. Their disjointness is checked by ScalarChain. In a
  // line batch this avoids decoding a delimiter twice on every field.
  struct Step {
    unsigned char ascii[128]{};
    int repeat = -1, take = -1;
  };

  base::Vec<Step> steps;
  bool line_end = false;

  void build_steps(const Alphabet& a) {
    using detail::Op;
    auto& actions = tail->actions;
    if (actions.empty()) return;
    unsigned n = 0;
    for (auto& action : actions) {
      if (action.op == Op::end && &action == &actions.back() && action.id) {
        line_end = true;
        break;
      }
      if (action.op != Op::byte || !action.minimum || action.minimum > 32 - n ||
          (key.empty() && &action == &actions.back() && action.loop))
        return;
      n += action.minimum;
    }
    if (!n) return;
    steps.resize(n + 1);
    unsigned i = 1;
    int repeat = -1;
    for (auto& action : actions) {
      if (action.op == Op::end) break;
      for (unsigned j = 0; j < action.minimum; ++j, ++i) {
        auto& step = steps[i];
        step.take = action.id;
        step.repeat = repeat;
        for (unsigned c = 0; c < 128; ++c)
          step.ascii[c] = a.sets[action.id].ascii.has(c)               ? i + 1
                          : repeat >= 0 && a.sets[repeat].ascii.has(c) ? i
                                                                       : 0;
        repeat = -1;
      }
      if (action.loop) repeat = action.id;
    }
  }

  [[gnu::always_inline]] bool consume_steps(const Alphabet& a, View s,
                                            size_t& pos) const {
    if (steps.empty())
      return tail->consume<true>(a, s, pos, false, nullptr, indexes.data());
    size_t i = 1;
    do {
      if (pos == s.size()) return false;
      auto& step = steps[i];
      unsigned c = static_cast<unsigned char>(s[pos]);
      if (c < 128) {
        i = step.ascii[c];
        ++pos;
        if (!i) return false;
      } else {
        int cp = utf8::impl::read(s, pos);
        if (indexes[step.take].has(cp))
          ++i;
        else if (step.repeat < 0 || !indexes[step.repeat].has(cp))
          return false;
      }
    } while (i < steps.size());
    return !line_end || pos == s.size() || s[pos] == '\n';
  }

  void build(const detail::Program& p, const Alphabet& a,
             base::Span<const int> head) {
    using detail::Op;
    int pc = p.entry;
    if (p.code[pc].op == Op::begin && p.code[pc].a) {
      pc = p.code[pc].b;
      lines = true;
    }
    if (head.empty() && (!lines || !p.min_bytes ||
                         base::any_of(p.code.begin(), p.code.end(), [](auto n) {
                           return n.op == Op::boundary;
                         })))
      return;
    for (int c : head) {
      if (c >= 128 || p.code[pc].op != Op::byte) return;
      auto spans = Spans(a.sets[p.code[pc].a].spans);
      if (spans.size() != 1 || spans.front().lo != c || spans.front().hi != c)
        return;
      key += char(c);
      pc = p.code[pc].b;
    }
    if (!key.empty() && key.size() <= 8) {
      __builtin_memcpy(&value, key.data(), key.size());
      __builtin_memset(&mask, 255, key.size());
    }
    if (pc &&
        ScalarChain::deterministic(p, a, pc, head.empty() ? -1 : head.front())) {
      tail = base::make_box<ScalarChain>(p, a, pc);
      build_steps(a);
      indexes.resize(a.sets.size());
      for (size_t i = 0; i < a.sets.size(); ++i)
        indexes[i].build(a.sets[i].spans);
    }
  }

  // A line-anchored chain can cross LF (e.g. via Unicode whitespace).
  // Give all failed starts together a single input length. If they
  // exhaust this budget the ordinary search owns the complete result.
  base::Option<size_t> count_lines(const Alphabet& a, View s) const {
    size_t budget = s.size(), total = 0;
    for (size_t at = 0; at < s.size();) {
      size_t consumed = 0;
      if (consume_steps(a, s.substr(at), consumed)) {
        ++total;
        at += consumed;
        if (s[at - 1] == '\n') continue;
      } else {
        if (consumed > budget) return {};
        budget -= consumed;
      }
      if (at == s.size()) break;
      if (s[at] != '\n') {
        at = s.find('\n', at);
        if (at == View::npos) break;
      }
      ++at;
    }
    return total;
  }

  base::Option<size_t> count(const Alphabet& a, View s) const {
    if (key.empty()) return count_lines(a, s);
    auto prefix = [&](size_t at) {
      if (!mask || s.size() - at < 8) return s.substr(at).starts_with(key);
      uint64_t bits;
      __builtin_memcpy(&bits, s.data() + at, 8);
      return (bits & mask) == value;
    };
    size_t total = 0, at = 0;
    while (s.size() - at >= key.size()) {
      at = s.find(key.front(), at);
      if (at == View::npos) break;
      if ((!lines || !at || s[at - 1] == '\n') && prefix(at)) {
        if (!steps.empty()) {
          size_t pos = at + key.size();
          if (consume_steps(a, s, pos)) {
            ++total;
            at = pos;
            continue;
          }
        } else {
          detail::Capture hit;
          if (tail->match<true>(a, s.substr(at + key.size()), false, &hit,
                                indexes.data())) {
            ++total;
            at += key.size() + hit->size();
            continue;
          }
        }
      }
      ++at;
    }
    return total;
  }
};

// A required literal after disjoint, non-empty runs fixes their right
// edges. Walk them backwards up to their upper bounds, then let the
// original matcher resolve assertions, captures and the remaining suffix.
struct ScalarPrefix {
  struct Run {
    int set;
    size_t min, max;
  };

  Run runs[4]{};
  Run suffix{};
  size_t count = 0;

  struct Pivot : ScalarWindow {
    base::Once once;
    ScalarIndex members;
  };

  base::Box<Pivot> window;
  base::Box<ScalarBatch> batch;
  base::Vec<int> literal;
  size_t width = 0;
  detail::Filter pair;
  detail::Starts starts;
  int after = -1;

  bool build(const Compiler& c, const Alphabet& a) {
    using detail::Op;
    auto alternatives = [&](auto&& self, int id, detail::Bits& bytes) -> bool {
      auto n = c.tree[id];
      if (n.op == Op::alt)
        return self(self, n.a, bytes) && self(self, n.b, bytes);
      if (n.op == Op::seq || n.op == Op::group) return self(self, n.a, bytes);
      if (n.op != Op::byte) return false;
      auto& set = a.sets[n.a];
      if (set.spans.empty() || set.spans.back().hi >= 128) return false;
      for (int i = 0; i < 2; ++i) bytes.words[i] |= set.ascii.words[i];
      return true;
    };
    bool direct = true;
    auto append_run = [&](int set, size_t min, size_t max) {
      if (width && direct && count && !suffix.min) {
        suffix = {set, min, max};
        return true;
      }
      if (width || count == base::size(runs) ||
          (count &&
           !disjoint(a.sets[runs[count - 1].set].spans, a.sets[set].spans)))
        return false;
      runs[count++] = {set, min, max};
      return true;
    };
    // Only a concatenation prefix is mandatory. Stop at a split or an
    // optional node even when the branch starts with a tempting literal.
    auto visit = [&](auto&& self, int id) -> bool {
      if (suffix.min) return false;
      auto n = c.tree[id];
      switch (n.op) {
        case Op::seq:
          return self(self, n.a) && self(self, n.b);
        case Op::group:
          direct = false;
          return self(self, n.a);
        case Op::empty:
          return true;
        case Op::boundary:
        case Op::begin:
          direct = false;
          return true;
        case Op::repeat: {
          return n.b && c.tree[n.a].op == Op::byte &&
                 append_run(c.tree[n.a].a, size_t(n.b), size_t(n.c));
        }
        case Op::alt: {
          detail::Bits bytes;
          if (!count && !width && alternatives(alternatives, id, bytes))
            starts = detail::Starts(bytes);
          return false;
        }
        case Op::byte: {
          const auto& spans = a.sets[n.a].spans;
          if (spans.size() != 1 || spans[0].lo != spans[0].hi)
            return append_run(n.a, 1, 1);
          int cp = spans[0].lo;
          if (!width && count > 1 && a.sets[runs[count - 1].set].has(cp))
            return false;
          literal.push_back(cp);
          auto n = utf8::impl::width(cp);
          if (!width && n > 1)
            pair.add(256 - (256 >> n) + (cp >> (6 * (n - 1))), width);
          width += n;
          pair.add(cp < 128 ? cp : 128 | (cp & 63), width - 1);
          return literal.size() < 32;
        }
        default:
          return false;
      }
    };
    // A complete sequence of disjoint runs, a required literal and a
    // final greedy run has no competing split at the first valid pivot.
    // Partial prefixes still use the same candidate finder.
    if (!visit(visit, c.root) || !direct ||
        (suffix.min && a.sets[runs[count - 1].set].has(literal.front())))
      suffix.min = 0;
    if (starts.a >= 0) return true;
    if (width) {
      if (!count && literal.front() < 128) batch = base::make_box<ScalarBatch>();
      return width > 1 || pair.byte != ' ';
    }
    if (!count) return false;
    if (count == 1) {
      auto& first = a.sets[runs[0].set];
      if (first.spans.empty() || first.spans.back().hi < 128 ||
          base::popcount(first.ascii.words[0]) +
                  base::popcount(first.ascii.words[1]) >
              2)
        return false;
    }
    // A small ASCII separator is often more selective than either of
    // the adjacent Unicode predicates. Rewind only on a confirmed byte.
    for (size_t k = 1; k < count; ++k) {
      auto& set = a.sets[runs[k].set];
      if (set.spans.empty() || set.spans.back().hi >= 128) continue;
      auto marker = detail::Starts(set.ascii);
      auto rare = [](int x) { return x > 32 && (x == '_' || !detail::word(x)); };
      if (!rare(marker.a) || (marker.b >= 0 && !rare(marker.b))) continue;
      starts = marker;
      count = k;
      return true;
    }
    // When both neighbors have the same predicate, looking for one
    // of them cannot tell the two runs apart. Prefer the separator
    // and confirm the immediate neighbor on each side.
    for (size_t k = 1; k + 1 < count; ++k) {
      if (runs[k].max != 1 || !same_ranges(a.sets[runs[k - 1].set].spans,
                                           a.sets[runs[k + 1].set].spans))
        continue;
      after = runs[k + 1].set;
      count = k;
      window = base::make_box<Pivot>();
      return true;
    }
    // Prefer a repeated run with a constrained left edge. A first
    // predicate with fewer possible ASCII starts can be more selective.
    auto weight = [&](int set) {
      auto& bytes = a.sets[set].ascii;
      return base::popcount(bytes.words[0]) + base::popcount(bytes.words[1]);
    };
    // ASCII weight is a poor proxy for a large property such as
    // Letter or Symbol in multilingual text. Keep the constrained
    // right edge when an unbounded leading class spans many ranges.
    if (runs[count - 1].min == 1 &&
        weight(runs[0].set) < weight(runs[count - 1].set) &&
        (runs[0].max == 1 || a.sets[runs[0].set].spans.size() <= 8))
      count = 1;
    --count;
    window = base::make_box<Pivot>();
    return true;
  }

  size_t rewind(const Alphabet& a, View s, size_t pos, size_t at,
                const ScalarRows* rows = nullptr) const {
    for (size_t j = count; j;) {
      auto r = runs[--j];
      size_t matched = 0;
      while (at > pos && matched < r.max) {
        auto prev = utf8::impl::previous(s, at, pos);
        if (!(rows ? rows->contains(a, r.set, prev.value)
                   : a.sets[r.set].has(prev.value)))
          break;
        at = prev.start;
        ++matched;
      }
      if (matched < r.min) return View::npos;
    }
    return at;
  }

  size_t class_start(const Alphabet& a, View s, size_t pos) const {
    if (s.size() - pos < 512) return pos;
    if (detail::prefix_period(s.substr(pos), 128)) return pos;
    auto& set = a.sets[runs[count].set];
    window->once.run([&] {
      window->members.build(set.spans);
      window->build(set, count ? &a.sets[runs[count - 1].set] : nullptr);
    });
    // Validate a pivot before rewinding. Disjoint adjacent classes
    // ensure each preceding run is visited at most once per level.
    bool repeated = runs[count].min >= 2;
    auto matches = [&](size_t& end) {
      int cp = utf8::impl::scalar(s, end);
      return unsigned(cp) < 128 ? set.ascii.has(cp) : window->members.has(cp);
    };
    auto try_at = [&](size_t at) {
      size_t end = at;
      if (!matches(end) || (repeated && (end == s.size() || !matches(end))))
        return View::npos;
      if (after >= 0 &&
          (end == s.size() || !a.sets[after].has(utf8::impl::scalar(s, end))))
        return View::npos;
      return rewind(a, s, pos, at);
    };
    size_t i = pos + (count != 0);
    for (; s.size() - i >= 32; i += 27) {
      auto mask = window->candidates(s.data() + i, count, repeated);
      for (; mask; mask &= mask - 1) {
        auto found = try_at(i + base::countr_zero(mask));
        if (found != View::npos) return found;
      }
    }
    for (; i < s.size(); ++i) {
      auto found = try_at(i);
      if (found != View::npos) return found;
    }
    return View::npos;
  }

  size_t start(const Alphabet& a, View s, size_t pos, const ScalarRows* rows,
               size_t& end, bool existence = false) const {
    if (starts.a >= 0) {
      for (auto i = pos; (i = starts.next(s, i)) != View::npos; ++i) {
        auto found = rewind(a, s, pos, i, rows);
        if (found != View::npos) return found;
      }
      return View::npos;
    }
    if (window) return class_start(a, s, pos);
    if (s.size() - pos < width) return View::npos;
    const size_t last = s.size() - width;
    for (size_t i = pos; i <= last; ++i) {
      if (pair.second < 0) {
        auto byte = detail::sparse_byte(s, i + pair.offset, char(pair.byte));
        if (byte == View::npos) return byte;
        i = byte - pair.offset;
      } else {
        i = pair.next(s, i, last);
        if (i == View::npos) return i;
      }
      size_t at = i;
      bool ok = true;
      for (int cp : literal) {
        if (utf8::impl::scalar(s, at) != cp) {
          ok = false;
          break;
        }
      }
      if (!ok) continue;
      auto found = rewind(a, s, pos, i, rows);
      if (found == View::npos) continue;
      if (suffix.min && rows) {
        size_t length = 0;
        auto limit = existence ? suffix.min : suffix.max;
        while (at < s.size() && length < limit) {
          auto next = at;
          int cp = utf8::impl::read(s, next);
          if (!rows->contains(a, suffix.set, cp)) break;
          at = next;
          ++length;
        }
        if (length >= suffix.min) end = at;
      }
      return found;
    }
    return View::npos;
  }
};

}  // namespace rexc::unicode::impl

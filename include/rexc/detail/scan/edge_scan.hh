#pragma once
#include "../base/util.hh"
#include "../compiler/compiler.hh"
#include "../engine/run.hh"
#include "delimited.hh"
#include "word_runs.hh"

namespace rexc::detail {

// Resolve a fixed suffix once, then recover its earliest admissible start.
// A greedy trailing star may absorb the remainder of the first run if its
// alphabet includes the entire leading class and every marker byte.
struct EdgeScan {
  enum Kind {
    none,
    fixed,
    anchored,
    inner,
    word_suffix,
    between_words,
    word_run,
    word_class,
    enclosed,
    separated,
    records,
    field_chain,
    final_run,
    escaped,
    fallback_run
  };

  Kind kind = none;
  int head = -1, tail = -1, fallback = -1, stop = -1;
  int escape_tail = -1;
  size_t length = 0;
  char marker[64]{};
  Filter filter;

  // Repeated records with disjoint fields. Only the leading byte can
  // start a record, so an incomplete chain never needs to be replayed.
  // As for word runs, length and upper bound the number of repetitions.
  Interval record_leads{Bits{}};
  size_t upper = 0;

  bool chunks(const Compiler& c) {
    const auto& t = c.tree;
    auto root = t[c.root];
    if (root.op != Op::repeat || root.b <= 0 || root.c < root.b ||
        t[root.a].op != Op::seq)
      return false;
    auto pair = t[t[root.a].a], last = t[t[root.a].b];
    if (pair.op != Op::seq || last.op != Op::repeat || last.b || last.c >= 0 ||
        t[last.a].op != Op::byte)
      return false;
    auto first = t[pair.a], mid = t[pair.b];
    if (first.op != Op::byte || mid.op != Op::repeat || mid.b != 1 ||
        mid.c >= 0 || t[mid.a].op != Op::byte)
      return false;
    auto a = first.a, b = t[mid.a].a, d = t[last.a].a;
    const auto& sets = c.p.sets;
    if (!Candidate::disjoint(sets[a], sets[b]) ||
        !Candidate::disjoint(sets[b], sets[d]) ||
        !Candidate::disjoint(sets[a], sets[d]))
      return false;
    head = a;
    tail = b;
    fallback = d;
    record_leads = Interval(sets[a]);
    length = root.b;
    upper = root.c;
    kind = records;
    return true;
  }

  enum Field : unsigned char { outside, lead, body, separator };

  void classify(const Program& p, unsigned char* table) const {
    for (unsigned i = 0; i < 256; ++i)
      table[i] = p.sets[head].has(i)       ? lead
                 : p.sets[tail].has(i)     ? body
                 : p.sets[fallback].has(i) ? separator
                                           : outside;
  }

  Capture record_search(View s, size_t pos, const unsigned char* table) const {
    auto field = [&](size_t i) {
      return i < s.size() ? table[static_cast<unsigned char>(s[i])]
                          : static_cast<unsigned char>(outside);
    };
    // Each record needs a lead and at least one body byte. At a record
    // boundary the first byte often qualifies without a vector search.
    if (pos >= s.size()) return {};
    while (s.size() - pos >= 2 * length) {
      if (field(pos) != lead) {
        ++pos;
        if (record_leads.hi >= 0) {
          pos = next_in(s, pos, record_leads);
          if (pos == View::npos) break;
        } else {
          while (pos < s.size() && field(pos) != lead) ++pos;
        }
        if (s.size() - pos < 2 * length) break;
      }
      const auto start = pos;
      size_t end = pos, count = 0;
      do {
        ++pos;
        if (field(pos) != body) break;
        do {
          ++pos;
        } while (field(pos) == body);
        while (field(pos) == separator) ++pos;
        end = pos;
      } while (++count < upper && field(pos) == lead);
      if (count >= length) return s.substr(start, end - start);
    }
    return {};
  }

  // Both boundaries force the entire ASCII word to match. Any
  // nonempty interval of repetitions of a word subset can therefore
  // use the same word iterator, independent of greedy/lazy ordering.
  constexpr bool word_bounds(const auto& p, int pc) {
    ClassRepeat run(p, pc);
    if (run.set < 0) return false;
    auto end = p.code[run.next];
    if (end.op != Op::boundary || end.b) return false;
    const auto& set = p.sets[run.set];
    for (int i = 0; i < 4; ++i)
      if (set.words[i] & ~word_bytes.words[i]) return false;
    kind =
        run.maximum == View::npos && set == word_bytes ? word_run : word_class;
    length = run.minimum;
    upper = run.maximum;
    head = run.set;
    return true;
  }

  bool each_word(const auto& p, View s, auto emit) const {
    const auto& set = p.sets[head];
    return WordRuns::each(s, length, [&](size_t begin, size_t len) {
      if (len > upper) return false;
      for (size_t i = begin; i < begin + len; ++i)
        if (!set.has(static_cast<unsigned char>(s[i]))) return false;
      return emit(begin, len);
    });
  }

  // H T* (literal F+)+. A disjoint separator fixes both cuts.
  // Prove the mandatory and repeated copies have the same predicates.
  constexpr bool chain(const auto& p, int pc) {
    auto first = p.code[pc];
    int rest = Delimited::star(p, first.b);
    if (rest < 0) return false;
    for (int k = 0; k < 4; ++k)
      if (p.sets[first.a].words[k] & ~p.sets[rest].words[k]) return false;
    pc = p.code[first.b].b;
    int start = pc;
    unsigned width = 0;
    while (p.code[pc].op == Op::byte && Candidate::plus(p, pc) < 0) {
      Interval r(p.sets[p.code[pc].a]);
      if (r.lo != r.hi || width == sizeof(marker)) return false;
      marker[width++] = char(r.lo);
      pc = p.code[pc].b;
    }
    auto split = Candidate::plus(p, pc);
    if (!width || split <= 0) return false;
    auto loop = p.code[split];
    if (loop.op != Op::alt || loop.b || loop.a <= split) return false;
    int repeat = loop.a;
    while (start != pc) {
      auto n = p.code[repeat];
      if (n.op != Op::byte || n.a != p.code[start].a) return false;
      start = p.code[start].b;
      repeat = n.b;
    }
    int field = p.code[pc].a;
    auto key = static_cast<unsigned char>(marker[0]);
    if (p.code[repeat].a != field || Candidate::plus(p, repeat) != split ||
        p.sets[rest].has(key) || p.sets[field].has(key))
      return false;
    head = first.a;
    tail = rest;
    fallback = field;
    length = width;
    kind = field_chain;
    return true;
  }

  Capture chain_search(const auto& p, View s, size_t start) const {
    View separator(marker, length);
    auto in = [&](int set, size_t i) {
      return p.sets[set].has(static_cast<unsigned char>(s[i]));
    };
    if (s.size() - start < length + 2) return {};
    for (size_t i = start + 1; i < s.size(); ++i) {
      i = s.find(marker[0], i);
      if (i == View::npos || s.size() - i <= length) break;
      if (!s.substr(i).starts_with(separator) || !in(fallback, i + length))
        continue;
      // No two separators can rewind through the same run.
      auto begin = i;
      while (begin > start && in(tail, begin - 1)) --begin;
      while (begin < i && !in(head, begin)) ++begin;
      if (begin == i) continue;
      auto end = i;
      do {
        end += length + 1;
        while (end < s.size() && in(fallback, end)) ++end;
      } while (s.size() - end > length && s.substr(end).starts_with(separator) &&
               in(fallback, end + length));
      return s.substr(begin, end - begin);
    }
    return {};
  }

  // A repeated pair of disjoint one- and two-byte alternatives. Both
  // delimiters must be the same byte and cannot start either body arm.
  constexpr bool escape_loop(const auto& p, int pc) {
    auto first = p.code[pc], loop = p.code[first.b];
    if (loop.op != Op::alt) return false;
    auto arms = p.code[loop.a], last = p.code[loop.b];
    if (arms.op != Op::alt || last.op != Op::byte || last.b || first.a != last.a)
      return false;
    Interval quote(p.sets[first.a]);
    if (quote.lo < 0 || quote.lo != quote.hi) return false;
    auto plain = p.code[arms.a], escape = p.code[arms.b];
    if (plain.b != first.b) base::swap(plain, escape);
    if (plain.op != Op::byte || plain.b != first.b || escape.op != Op::byte)
      return false;
    auto next = p.code[escape.b];
    if (next.op != Op::byte || next.b != first.b ||
        p.sets[plain.a].has(quote.lo) || p.sets[escape.a].has(quote.lo) ||
        !Candidate::disjoint(p.sets[plain.a], p.sets[escape.a]))
      return false;
    head = quote.lo;
    tail = plain.a;
    fallback = escape.a;
    escape_tail = next.a;
    kind = escaped;
    return true;
  }

  constexpr void build(const auto& p) {
    if (p.names.size() != 1) return;
    int pc = p.entry;
    if (p.straight) {
      if (!p.length) return;
      while (p.code[pc].op == Op::byte) pc = p.code[pc].b;
      if (p.code[pc].op == Op::end && !p.code[pc].b && !p.code[pc].a)
        kind = fixed;
      return;
    }
    // A literal opener and a body that excludes only its terminator
    // uniquely determine the end. A missing terminator rules out every
    // later start as well.
    auto open = p.code[pc];
    if (open.op == Op::byte) {
      if (chain(p, pc) || escape_loop(p, pc)) return;
      auto finish = Candidate::plus(p, pc);
      if (finish > 0) {
        auto end = p.code[finish];
        if (end.op == Op::end && !end.a && !end.b) {
          head = open.a;
          kind = final_run;
          return;
        }
      }
      auto loop = open.b;
      if (p.code[loop].op == Op::byte) {
        auto first = p.code[loop];
        if (Delimited::star(p, first.b) == first.a) loop = first.b;
      }
      auto body = Delimited::star(p, loop);
      auto close = p.code[body >= 0 ? p.code[loop].b : 0];
      if (body >= 0 && close.op == Op::byte && !close.b) {
        Interval a(p.sets[open.a]), b(p.sets[close.a]);
        auto excluded = p.sets[body];
        excluded.invert();
        if (a.lo >= 0 && a.lo == a.hi && b.lo >= 0 && b.lo == b.hi &&
            excluded == p.sets[close.a]) {
          kind = enclosed;
          head = a.lo;
          tail = b.lo;
          length = loop == open.b ? 0 : 1;
          return;
        }
      }
    }
    // C* D | E, with three arbitrary byte predicates. A failed greedy
    // arm proves that no start inside the same run can reach D either.
    auto split = p.code[pc];
    if (split.op == Op::alt && split.a < pc && split.b < pc) {
      // A [^B]* B | B always ends at the next B. Every earlier
      // occurrence of A belongs to the same delimited field.
      auto open = p.code[split.a], sep = p.code[split.b];
      if (open.op == Op::byte && sep.op == Op::byte && !sep.b) {
        int body = Delimited::star(p, open.b);
        if (body >= 0) {
          auto close = p.code[p.code[open.b].b];
          auto excluded = p.sets[body];
          excluded.invert();
          Interval x(p.sets[open.a]), y(p.sets[sep.a]);
          if (close.op == Op::byte && !close.b && close.a == sep.a &&
              excluded == p.sets[sep.a] && x.lo == x.hi && y.lo == y.hi &&
              x.lo != y.lo) {
            kind = separated;
            head = x.lo;
            tail = y.lo;
            return;
          }
        }
      }
      auto loop = Delimited::star(p, split.a);
      auto last = p.code[p.code[split.a].b], other = p.code[split.b];
      if (loop >= 0 && last.op == Op::byte && !last.b && other.op == Op::byte &&
          !other.b) {
        head = loop;
        tail = last.a;
        fallback = other.a;
        auto outside = p.sets[head];
        outside.invert();
        Interval boundary(outside);
        if (boundary.lo == boundary.hi) stop = boundary.lo;
        kind = fallback_run;
        return;
      }
    }
    bool boundary = p.code[pc].op == Op::boundary;
    if (boundary) {
      pc = p.code[pc].b;
      if (word_bounds(p, pc)) return;
      int next = Candidate::plus(p, pc);
      if (next < 0) {
        auto first = p.code[pc];
        if (first.op != Op::byte) return;
        head = Delimited::star(p, first.b);
        if (head < 0 || p.sets[head] != word_bytes) return;
        for (int k = 0; k < 4; ++k)
          if (p.sets[first.a].words[k] & ~word_bytes.words[k]) return;
        fallback = first.a;
        next = p.code[first.b].b;
      } else {
        if (p.sets[p.code[pc].a] != word_bytes) return;
        head = p.code[pc].a;
      }
      pc = next;
      next = Candidate::plus(p, pc);
      if (next >= 0) {
        if (fallback >= 0) return;
        tail = p.code[pc].a;
        if (!Candidate::disjoint(p.sets[head], p.sets[tail])) return;
        pc = next;
      }
    } else {
      head = Delimited::star(p, pc);
      if (head < 0) return;
      pc = p.code[pc].b;
    }
    while (p.code[pc].op == Op::byte) {
      auto n = p.code[pc];
      if (tail >= 0 && n.a == tail) break;
      Interval r(p.sets[n.a]);
      if (r.lo < 0 || r.lo != r.hi || length >= sizeof(marker)) return;
      if (boundary && !word(r.lo)) return;
      filter.add(r.lo, length);
      marker[length++] = char(r.lo);
      pc = n.b;
    }
    if (!length) return;
    if (boundary) {
      if (tail >= 0) {
        auto first = pc;
        size_t minimum = 0;
        while (p.code[first].op == Op::byte &&
               p.sets[p.code[first].a] == word_bytes) {
          ++minimum;
          first = p.code[first].b;
        }
        int body = Delimited::star(p, first);
        if (body >= 0 && p.sets[body] == word_bytes) {
          auto end = p.code[p.code[first].b];
          if (minimum && end.op == Op::boundary && !end.b) {
            kind = word_run;
            length = minimum;
            head = body;
            return;
          }
        }
        int next = Candidate::plus(p, pc);
        if (next < 0 || p.code[pc].a != tail || p.code[next].a != head) return;
        pc = Candidate::plus(p, next);
        if (pc < 0) return;
      }
      if (p.code[pc].op == Op::boundary && !p.code[pc].b)
        kind = tail < 0 ? word_suffix : between_words;
    } else if (p.code[pc].op == Op::end && !p.code[pc].b && !p.code[pc].a) {
      kind = anchored;
    } else {
      tail = Delimited::star(p, pc);
      if (tail < 0 || p.code[pc].b) return;
      for (size_t i = 0; i < length; ++i)
        if (!p.sets[head].has((unsigned char)marker[i])) return;
      auto outside = p.sets[tail];
      outside.invert();
      if (Candidate::disjoint(outside, p.sets[head])) kind = inner;
    }
  }

  // Each of these scans both locates the earliest possible start and
  // consumes the longest possible span there. Comparing the endpoints is
  // sufficient for a full match or a prefix match as well.
  bool complete() const {
    return kind == fixed || kind == inner || kind == word_run ||
           kind == word_class || kind == anchored || kind == word_suffix ||
           kind == between_words || kind == field_chain || kind == final_run ||
           kind == escaped || kind == fallback_run;
  }

  // In H* T | F, if H excludes just one byte and T accepts it, each
  // complete segment through that delimiter is exactly one greedy match.
  // In the final open segment only the last T and subsequent F bytes count.
  size_t count_segments(const auto& p, View text) const {
    size_t hits = 0;
    const auto first = sparse_byte(text, 0, char(stop));
    if (first != View::npos) {
      const auto end = text.rfind(char(stop)) + 1;
      hits = end - count_bytes(text.substr(0, end), p.sets[head]);
      text.remove_prefix(end);
    }
    const auto& exits = p.sets[tail];
    size_t end = text.size();
    while (end && !exits.has(static_cast<unsigned char>(text[end - 1]))) {
      if (end < 32)
        --end;
      else
        end -= base::countl_zero(ByteMask{exits}.mask(text.data() + end - 32));
    }
    return hits + (end != 0) + count_bytes(text.substr(end), p.sets[fallback]);
  }

  Capture greedy(const auto& p, View s, size_t start, size_t& resume) const {
    auto in = [&](int id, size_t i) {
      return p.sets[id].has(static_cast<unsigned char>(s[i]));
    };
    while (start < s.size()) {
      if (start >= resume) {
        resume = start;
        size_t end = start;
        if (stop >= 0 && s.size() - start >= 32 && in(head, start) &&
            in(head, start + 1)) {
          // The exit can consume the first byte outside the greedy run.
          // Search backwards only inside this run, including that byte.
          auto limit = sparse_byte(s, start + 2, char(stop));
          resume = limit == View::npos ? s.size() : limit + 1;
          end = resume;
          while (end > start && !in(tail, end - 1)) {
            if (end - start < 32) {
              --end;
              continue;
            }
            end -= base::countl_zero(
                ByteMask{p.sets[tail]}.mask(s.data() + end - 32));
          }
        } else {
          do {
            if (in(tail, resume)) end = resume + 1;
            if (!in(head, resume++)) break;
          } while (resume < s.size());
        }
        // Even the bytes after the last valid exit have been inspected.
        // Carry that proof across non-overlapping iterator increments.
        if (end != start) return s.substr(start, end - start);
      }
      for (; start < resume; ++start)
        if (in(fallback, start)) return s.substr(start, 1);
    }
    return {};
  }

  // The end assertion fixes the marker position. Recover the earliest
  // start directly, without entering the unanchored candidate loop.
  Capture suffix(const auto& p, View s, size_t start) const {
    if (kind == fixed) {
      if (s.size() - start < p.length) return {};
      size_t i = s.size() - p.length;
      for (int pc = p.entry; p.code[pc].op == Op::byte; pc = p.code[pc].b)
        if (!p.sets[p.code[pc].a].has((unsigned char)s[i++])) return {};
      return s.substr(s.size() - p.length);
    }
    if (s.size() - start < length || !s.ends_with(View(marker, length)))
      return {};
    return s.substr(
        ByteMask{p.sets[head]}.run_start(s, s.size() - length, start));
  }

  Capture search(const auto& p, View s, size_t start) const {
    if (kind == field_chain) return chain_search(p, s, start);
    if (kind == escaped) {
      while ((start = s.find(char(head), start)) != View::npos) {
        auto i = start + 1;
        while (i < s.size()) {
          auto c = static_cast<unsigned char>(s[i]);
          if (c == head) return s.substr(start, i + 1 - start);
          if (p.sets[tail].has(c))
            ++i;
          else if (p.sets[fallback].has(c) && i + 1 < s.size() &&
                   p.sets[escape_tail].has(static_cast<unsigned char>(s[i + 1])))
            i += 2;
          else
            break;
        }
        // Opening at any escaped delimiter would resume in the very
        // same state after it, so that attempt would also fail here.
        if (i == s.size()) break;
        start = i + 1;
      }
      return {};
    }
    if (kind == final_run) {
      auto pos = s.size();
      while (pos > start &&
             p.sets[head].has(static_cast<unsigned char>(s[pos - 1])))
        --pos;
      return pos < s.size() ? Capture(s.substr(pos)) : Capture{};
    }
    if (kind == enclosed) {
      while ((start = s.find(char(head), start)) != View::npos) {
        auto end = s.find(char(tail), start + 1);
        if (end == View::npos) break;
        if (end - start > length) return s.substr(start, end - start + 1);
        start = end;
      }
      return {};
    }
    if (kind == separated) {
      auto end = s.find(char(tail), start);
      if (end == View::npos) return {};
      auto begin = base::min(end, s.substr(0, end).find(char(head), start));
      return s.substr(begin, end + 1 - begin);
    }
    if (kind == fallback_run) {
      size_t resume = start;
      return greedy(p, s, start, resume);
    }
    if (kind == word_class) {
      if (start && word(static_cast<unsigned char>(s[start - 1])))
        while (start < s.size() && word(static_cast<unsigned char>(s[start])))
          ++start;
      Capture result;
      each_word(p, s.substr(start), [&](size_t i, size_t n) {
        result = s.substr(start + i, n);
        return true;
      });
      return result;
    }
    if (kind == word_run) {
      auto member = [&](size_t i) {
        return p.sets[head].has(static_cast<unsigned char>(s[i]));
      };
      if (start && member(start - 1))
        while (start < s.size() && member(start)) ++start;
      while (start < s.size()) {
        while (start < s.size() && !member(start)) ++start;
        auto begin = start;
        while (start < s.size() && member(start)) ++start;
        if (start - begin >= length) return s.substr(begin, start - begin);
      }
      return {};
    }
    if (kind == fixed || kind == anchored) return suffix(p, s, start);
    if (s.size() - start < length) return {};
    auto in = [&](int id, size_t i) {
      return p.sets[id].has((unsigned char)s[i]);
    };
    size_t last = s.size() - length;
    View key(marker, length);
    for (size_t at = start; at <= last; ++at) {
#ifdef REXC_DETAIL_AVX2
      // A sparse marker often needs only one memchr and one comparison.
      // After a false start use both filter bytes for the remaining run.
      if (kind == inner && at == start) {
        at = s.find(marker[0], start);
        if (at > last) break;
      } else
#endif
          if ((kind == between_words || kind == word_suffix) && length >= 2)
        at = scan_pair<false>(s, at, last, (unsigned char)marker[0],
                              (unsigned char)marker[length - 1], length - 1);
      else
        at = filter.next(s, at, last);
      if (at == View::npos) break;
      if (s.substr(at, length) != key) continue;
      size_t a = at, b = at + length;
      if (kind == between_words) {
        while (a > start && in(tail, a - 1)) --a;
        while (b < s.size() && in(tail, b)) ++b;
        if (a == at || b == at + length || b == s.size() || !in(head, b))
          continue;
        while (b < s.size() && in(head, b)) ++b;
      }
      if (kind == word_suffix && b < s.size() && in(head, b)) continue;
      if (kind == word_suffix || kind == between_words) {
        if (a == start || !in(head, a - 1)) continue;
      }
      a = ByteMask{p.sets[head]}.run_start(s, a, start);
      if ((kind == word_suffix || kind == between_words) && a && in(head, a - 1))
        continue;
      if (kind == word_suffix && fallback >= 0 && !in(fallback, a)) continue;
      if (kind == inner)
        while (b < s.size() && in(tail, b)) ++b;
      return s.substr(a, b - a);
    }
    return {};
  }
};

}  // namespace rexc::detail

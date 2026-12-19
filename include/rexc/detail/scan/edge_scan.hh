#pragma once
#include "../compiler/compiler.hh"
#include "../engine/run.hh"
#include "delimited.hh"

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
    enclosed,
    separated,
    records,
    fallback_run
  };

  Kind kind = none;
  int head = -1, tail = -1, fallback = -1;
  size_t length = 0;
  char marker[64]{};
  Filter filter;

  // Repeated records with disjoint fields. Only the leading byte can
  // start a record, so an incomplete chain never needs to be replayed.
  size_t lower = 0, upper = 0;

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
    lower = root.b;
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

  Capture record_search(const Program& p, View s, size_t pos,
                        const unsigned char* table) const {
    Interval leads(p.sets[head]);
    auto field = [&](size_t i) {
      return i < s.size() ? table[static_cast<unsigned char>(s[i])]
                          : static_cast<unsigned char>(outside);
    };
    while (pos < s.size()) {
      // Keep the vector skip for sparse records. The lookup table is
      // faster once a candidate starts or the lead set has gaps.
      if (leads.hi >= 0) {
        pos = next_in(s, pos, leads);
        if (pos == View::npos) break;
      } else {
        while (pos < s.size() && field(pos) != lead) ++pos;
        if (pos == s.size()) break;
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
      if (count >= lower) return s.substr(start, end - start);
    }
    return {};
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
        kind = fallback_run;
        return;
      }
    }
    bool boundary = p.code[pc].op == Op::boundary;
    if (boundary) {
      pc = p.code[pc].b;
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
      if (next < 0 || p.sets[p.code[pc].a] != word_bytes) return;
      head = p.code[pc].a;
      pc = next;
      next = Candidate::plus(p, pc);
      if (next >= 0) {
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
           kind == anchored || kind == word_suffix || kind == between_words;
  }

  Capture greedy(const auto& p, View s, size_t start, size_t& resume) const {
    auto in = [&](int id, size_t i) {
      return p.sets[id].has(static_cast<unsigned char>(s[i]));
    };
    while (start < s.size()) {
      if (start >= resume) {
        resume = start;
        size_t end = start;
        do {
          if (in(tail, resume)) end = resume + 1;
          if (!in(head, resume++)) break;
        } while (resume < s.size());
        // Even the bytes after the last valid exit have been inspected.
        // Carry that proof across non-overlapping iterator increments.
        if (end != start) return s.substr(start, end - start);
      }
      for (; start < resume; ++start)
        if (in(fallback, start)) return s.substr(start, 1);
    }
    return {};
  }

  Capture search(const auto& p, View s, size_t start) const {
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
      auto begin = std::min(end, s.substr(0, end).find(char(head), start));
      return s.substr(begin, end + 1 - begin);
    }
    if (kind == fallback_run) {
      size_t resume = start;
      return greedy(p, s, start, resume);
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
    if (kind == fixed) {
      if (s.size() - start < p.length) return {};
      size_t i = s.size() - p.length;
      for (int pc = p.entry; p.code[pc].op == Op::byte; pc = p.code[pc].b)
        if (!p.sets[p.code[pc].a].has((unsigned char)s[i++])) return {};
      return s.substr(s.size() - p.length);
    }
    if (s.size() - start < length) return {};
    auto in = [&](int id, size_t i) {
      return p.sets[id].has((unsigned char)s[i]);
    };
    size_t last = s.size() - length;
    View key(marker, length);
    for (size_t at = kind == anchored ? last : start; at <= last; ++at) {
      if (kind != anchored) {
        if ((kind == between_words || kind == word_suffix) && length >= 2)
          at = scan_pair<false>(s, at, last, (unsigned char)marker[0],
                                (unsigned char)marker[length - 1], length - 1);
        else
          at = filter.next(s, at, last);
        if (at == View::npos) break;
      }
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
      while (a > start && in(head, a - 1)) --a;
      if ((kind == word_suffix || kind == between_words) && a && in(head, a - 1))
        continue;
      if (kind == inner)
        while (b < s.size() && in(tail, b)) ++b;
      return s.substr(a, b - a);
    }
    return {};
  }
};

}  // namespace rexc::detail

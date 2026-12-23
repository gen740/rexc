#pragma once
#include "../base/util.hh"
#include "../engine/sequence.hh"

namespace rexc::detail {

// Recognize capture-free shapes in which a required byte determines
// the earliest eligible start, with no need to retry a variable-length body.
struct Delimited {
  int head = -1, body = -1, rest = -1;

  struct Field {
    int opener, content;
  };

  Field fields[4]{};
  unsigned count = 0;
  char marker[8]{};
  unsigned length = 0;
  int excluded = -1, separator = -1;

  // C* x C* consumes an entire run of C whenever it contains x.
  // Counting needs only the right boundary of each successful run.
  base::Option<size_t> count_marked_runs(View s) const {
    size_t total = 0;
    for (size_t pos = 0; pos < s.size();) {
      auto hit = sparse_byte(s, pos, marker[0]);
      if (hit == View::npos) break;
      ++total;
      auto end = sparse_byte(s, hit + 1, char(excluded));
      if (end == View::npos) break;
      // Frequent short runs favor the packed transition counter.
      if (total == 2 && end < 32) return {};
      pos = end + 1;
    }
    return total;
  }

  static constexpr int star(const auto& p, int pc) {
    auto n = p.code[pc];
    if (n.op != Op::alt) return -1;
    auto child = p.code[n.a];
    return child.op == Op::byte && child.b == pc ? child.a : -1;
  }

  constexpr Delimited() = default;

  constexpr explicit Delimited(const auto& p) {
    if (p.straight || p.names.size() != 1) return;
    int pc = p.entry;
    // C* C* ... x C* where x is in C. Consecutive stars over the
    // same class consume exactly the same spans as a single greedy star.
    head = star(p, pc);
    if (head >= 0) {
      do {
        pc = p.code[pc].b;
      } while (star(p, pc) == head);
      auto x = p.code[pc];
      if (x.op != Op::byte || star(p, x.b) != head || p.code[x.b].b) return;
      Interval r(p.sets[x.a]);
      if (r.lo == r.hi && p.sets[head].has(r.lo)) {
        auto outside = p.sets[head];
        outside.invert();
        Interval stop(outside);
        if (stop.lo == stop.hi) excluded = stop.lo;
        marker[0] = char(r.lo);
        length = 1;
      }
      return;
    }
    // A+ literal B+ C+ (D E*)?... with B a subset of C. The body
    // succeeds iff the first two bytes match B and C. Later fields are
    // optional, so consuming the maximal C run never precludes success.
    int next = Candidate::plus(p, pc);
    if (next < 0) return;
    head = p.code[pc].a;
    pc = next;
    unsigned used = 0;
    while (p.code[pc].op == Op::byte && Candidate::plus(p, pc) < 0) {
      auto n = p.code[pc];
      Interval r(p.sets[n.a]);
      if (used >= sizeof(marker) || r.lo != r.hi) return;
      marker[used++] = char(r.lo);
      pc = n.b;
    }
    if (!used || p.sets[head].has((unsigned char)marker[0])) return;
    next = Candidate::plus(p, pc);
    if (next < 0) return;
    body = p.code[pc].a;
    pc = next;
    // A+ x B+ y B+ with x outside both runs and y in B. Every
    // successful split on y consumes the same maximal B run.
    auto split = p.code[pc];
    if (used == 1 && split.op == Op::byte &&
        !p.sets[body].has((unsigned char)marker[0]) &&
        Candidate::plus(p, split.b) == 0 && p.code[split.b].a == body) {
      Interval r(p.sets[split.a]);
      if (r.lo == r.hi && p.sets[body].has(r.lo)) {
        separator = r.lo;
        length = used;
        return;
      }
    }
    next = Candidate::plus(p, pc);
    if (next < 0) return;
    rest = p.code[pc].a;
    auto outside = p.sets[rest];
    outside.invert();
    if (!Candidate::disjoint(p.sets[body], outside)) return;
    for (pc = next; pc; pc = p.code[pc].b) {
      auto opt = p.code[pc];
      if (opt.op != Op::alt || count >= base::size(fields)) return;
      auto open = p.code[opt.a];
      if (open.op != Op::byte) return;
      int content = star(p, open.b);
      if (content < 0 || p.code[open.b].b != opt.b) return;
      fields[count++] = {open.a, content};
    }
    length = used;
  }

  constexpr View search(const auto& p, View s, size_t start,
                        const unsigned char* members = nullptr) const {
    auto in = [&](int set, size_t i) {
      return p.sets[set].has((unsigned char)s[i]);
    };
    if (separator >= 0) {
      if (start >= s.size() || s.size() - start < 5) return {};
      for (size_t i = start + 1; i < s.size() - 3; ++i) {
        i = sparse_byte(s, i, marker[0]);
        if (i == View::npos || i >= s.size() - 3) break;
        if (!in(head, i - 1)) continue;
        size_t end = i + 1;
        while (end < s.size() && in(body, end)) ++end;
        // The separator must leave at least one byte on either side.
        if (end - i < 4 ||
            s.substr(i + 2, end - i - 3).find(char(separator)) == View::npos)
          continue;
        size_t first = i - 1;
        while (first > start && in(head, first - 1)) --first;
        return s.substr(first, end - first);
      }
      return {};
    }
    for (size_t i = start; i < s.size(); ++i) {
      if (length >= 2 && !__builtin_is_constant_evaluated()) {
        if (s.size() - i < length) break;
        i = scan_pair<false>(
            s, i, s.size() - length, static_cast<unsigned char>(marker[0]),
            static_cast<unsigned char>(marker[length - 1]), length - 1);
      } else
        i = s.find(marker[0], i);
      if (i == View::npos) break;
      size_t first = i;
      if (body < 0) {
        if (excluded >= 0) {
          auto before = s.substr(start, i - start).rfind(char(excluded));
          first = before == View::npos ? start : start + before + 1;
          auto end = s.find(char(excluded), i + 1);
          return s.substr(first, end == View::npos ? View::npos : end - first);
        }
        while (first > start && in(head, first - 1)) --first;
        size_t end = i + 1;
        while (end < s.size() && in(head, end)) ++end;
        return s.substr(first, end - first);
      }
      if (i == start || s.size() - i < length + 2 || !in(head, i - 1) ||
          !s.substr(i).starts_with(View(marker, length)))
        continue;
      size_t end = i + length;
      if (!in(body, end) || !in(rest, end + 1)) continue;
      while (first > start && in(head, first - 1)) --first;
      end += 2;
      if (members) {
        while (end < s.size() && members[static_cast<unsigned char>(s[end])])
          ++end;
      } else {
        while (end < s.size() && in(rest, end)) ++end;
      }
      for (unsigned j = 0; j < count && end < s.size(); ++j) {
        if (!in(fields[j].opener, end)) continue;
        ++end;
        while (end < s.size() && in(fields[j].content, end)) ++end;
      }
      return s.substr(first, end - first);
    }
    return {};
  }
};

}  // namespace rexc::detail

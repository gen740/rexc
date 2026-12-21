#pragma once

#include "../scan/scan.hh"

namespace rexc::detail {

// A mandatory byte after one or two disjoint runs identifies the only
// possible run boundary. All starts inside the first run have the same
// possible suffixes. Rewind only to the earliest eligible start.
struct Candidate {
  int byte = -1;
  int first = -1, second = -1;
  bool anchored = false;

  static constexpr bool disjoint(const Bits& a, const Bits& b) {
    for (int i = 0; i < 4; ++i)
      if (a.words[i] & b.words[i]) return false;
    return true;
  }

  static constexpr int plus(const auto& p, int pc) {
    auto n = p.code[pc];
    if (n.op != Op::byte) return -1;
    auto branch = p.code[n.b];
    if (branch.op != Op::alt) return -1;
    auto child = p.code[branch.a];
    if (child.op != Op::byte || child.b != n.b || child.a != n.a) return -1;
    return branch.b;
  }

  constexpr Candidate() = default;

  constexpr explicit Candidate(const auto& p) {
    int pc = p.entry;
    auto head = p.code[pc];
    if (head.op == Op::begin) {
      anchored = true;
      return;
    }
    // Unconditional capture boundaries are transparent to the filter.
    // The verifier still walks them and records the original offsets.
    auto after_tags = [&](int at) {
      while (p.code[at].op == Op::save) at = p.code[at].b;
      return at;
    };
    if (head.op == Op::boundary) {
      // Only the first byte of a word run can pass this boundary.
      // The verifier checks the byte preceding the requested offset.
      auto after = after_tags(head.b);
      auto next = p.code[after];
      if (next.op != Op::byte || p.sets[next.a] != word_bytes) return;
      pc = after;
    }
    pc = after_tags(pc);
    head = p.code[pc];
    if (head.op != Op::byte) return;
    int next = plus(p, pc);
    if (next >= 0) {
      next = after_tags(next);
      auto n = p.code[next];
      if (n.op != Op::byte || !disjoint(p.sets[head.a], p.sets[n.a])) return;
      first = head.a;
      pc = next;
      next = plus(p, pc);
      if (next >= 0) {
        next = after_tags(next);
        auto tail = p.code[next];
        if (tail.op != Op::byte || !disjoint(p.sets[n.a], p.sets[tail.a]))
          return;
        second = n.a;
        pc = next;
      }
    }
    Interval r(p.sets[p.code[pc].a]);
    if (r.lo == r.hi) byte = r.lo;
  }

  // If a match exists at m >= start, return a lower bound in [start,m].
  // Only the verifier can decide whether that bound is itself a match.
  [[gnu::always_inline]] constexpr size_t next(const auto& p, View s,
                                               size_t start) const {
    if (anchored) return start == 0 ? 0 : View::npos;
    if (byte < 0) return start;
    if (first < 0) {
      if (start < s.size() && s[start] == char(byte)) return start;
      return s.find(char(byte), start);
    }
    for (size_t i = start; i < s.size();) {
      auto hit = s.find(char(byte), i);
      if (hit == View::npos) break;
      i = hit + 1;
      if (second >= 0) {
        auto end = hit;
        while (hit > start && p.sets[second].has((unsigned char)s[hit - 1]))
          --hit;
        if (hit == end) continue;
      }
      auto end = hit;
      while (hit > start && p.sets[first].has((unsigned char)s[hit - 1])) --hit;
      if (hit < end) return hit;
    }
    return View::npos;
  }

  // Requires a failed search trial at start < s.size(). With a proven
  // delimiter, later starts in the same first run can only remove choices
  // from that trial. Otherwise the only safe step is one byte.
  [[gnu::always_inline]] constexpr size_t after_failure(const auto& p, View s,
                                                        size_t start) const {
    ++start;
    if (first >= 0 && byte >= 0)
      while (start < s.size() &&
             p.sets[first].has(static_cast<unsigned char>(s[start])))
        ++start;
    return start;
  }
};

}  // namespace rexc::detail

#pragma once
#include "scalar_chain.hh"
#include "../engine/sequence.hh"

namespace rexc::unicode::impl {

// An internal literal after two disjoint greedy runs fixes their right
// edge. Rewind to the earliest possible start and let the original
// matcher check the surrounding assertions and the remaining expression.
struct ScalarPrefix {
  int first, second;
  std::vector<int> literal;
  size_t width = 0;
  detail::Filter pair;

  bool build(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    int pc = p.entry;
    if (a.mixed || p.names.size() != 1) return false;
    if (p.code[pc].op == Op::boundary) pc = p.code[pc].b;
    first = p.code[pc].a;
    pc = detail::Candidate::plus(p, pc);
    if (pc <= 0) return false;
    second = p.code[pc].a;
    pc = detail::Candidate::plus(p, pc);
    if (pc <= 0 || !disjoint(a.sets[first].spans, a.sets[second].spans))
      return false;
    while (p.code[pc].op == Op::byte && literal.size() < 32) {
      const auto& set = a.sets[p.code[pc].a].spans;
      if (set.size() != 1 || set.front().lo != set.front().hi) break;
      int c = set.front().lo;
      if (literal.empty() && a.sets[second].has(c)) return false;
      literal.push_back(c);
      width += 1 + (c >= 128) + (c >= 2048) + (c >= 65536);
      int last = c < 128 ? c : 128 | (c & 63);
      if (literal.size() == 1) {
        pair.byte = last;
        pair.offset = width - 1;
      } else {
        pair.second = last;
        pair.gap = width - 1 - pair.offset;
      }
      pc = p.code[pc].b;
    }
    return literal.size() >= 2;
  }

  size_t start(const Alphabet& a, View s, size_t pos) const {
    if (s.size() - pos < width) return View::npos;
    auto last = s.size() - width;
    for (size_t i = pos; i <= last; ++i) {
      i = pair.next(s, i, last);
      if (i == View::npos) return i;
      size_t at = i;
      bool ok = true;
      for (int c : literal)
        if (utf8::impl::scalar(s, at) != c) {
          ok = false;
          break;
        }
      if (!ok) continue;
      at = i;
      for (int id : {second, first}) {
        size_t end = at;
        while (at > pos) {
          size_t prev = at - 1;
          while (prev > pos && at - prev < 4 && (s[prev] & 192) == 128) --prev;
          size_t next = prev;
          int c = utf8::impl::scalar(s.substr(0, at), next);
          if (next != at || !a.sets[id].has(c)) break;
          at = prev;
        }
        if (end == at) {
          ok = false;
          break;
        }
      }
      if (ok) return at;
    }
    return View::npos;
  }
};

}  // namespace rexc::unicode::impl

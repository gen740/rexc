#pragma once
#include <optional>

#include "../engine/sequence.hh"
#include "scan_cursor.hh"

namespace rexc::detail {

// Recognize C+literal and H C{0,n} literal T. The literal must be entirely
// inside C. In the bounded form H and T must be disjoint from C, making
// the preceding and following boundaries unique.
struct Suffix {
  char literal[32]{};
  int body = -1, head = -1, tail = -1;
  size_t length = 0, maximum = 0;
  int marker = -1;
  Starts delimiters;
  bool adjacent = false;
  constexpr Suffix() = default;

  constexpr explicit Suffix(const auto& p) {
    if (p.names.size() != 1 || p.straight) return;
    auto n = p.code[p.entry];
    if (n.op != Op::byte) return;
    int pc = Candidate::plus(p, p.entry);
    if (pc >= 0)
      body = n.a;
    else {
      head = n.a;
      pc = n.b;
      while (p.code[pc].op == Op::alt) {
        auto choice = p.code[pc];
        auto child = p.code[choice.a];
        if (child.op != Op::byte || child.b != choice.b ||
            (body >= 0 && body != child.a))
          return;
        body = child.a;
        ++maximum;
        pc = choice.b;
      }
      if (!maximum || !Candidate::disjoint(p.sets[head], p.sets[body])) return;
    }
    // H C{0,n} M T with M a single class inside C. A closing delimiter
    // identifies the only possible M and no earlier start can cross T.
    if (head >= 0 && p.code[pc].op == Op::byte) {
      auto m = p.code[pc];
      auto t = p.code[m.b];
      if (t.op == Op::byte && !t.b &&
          Candidate::disjoint(p.sets[t.a], p.sets[body])) {
        auto outside = p.sets[body];
        outside.invert();
        Starts ends(p.sets[t.a]);
        if (ends.a >= 0 && Candidate::disjoint(outside, p.sets[m.a])) {
          marker = m.a;
          delimiters = ends;
          tail = t.a;
          adjacent = head == tail && outside == p.sets[tail];
          length = 1;
          return;
        }
      }
    }
    size_t used = 0;
    while (pc) {
      auto b = p.code[pc];
      if (b.op != Op::byte) return;
      if (head >= 0 && !b.b) {
        tail = b.a;
        if (!Candidate::disjoint(p.sets[tail], p.sets[body])) return;
        break;
      }
      Interval r(p.sets[b.a]);
      if (r.lo != r.hi || !p.sets[body].has(r.lo) || used >= sizeof(literal))
        return;
      literal[used++] = char(r.lo);
      pc = b.b;
    }
    if (head < 0 || tail >= 0) length = used;
  }

  // The body is disjoint from both delimiters. The delimiters can
  // overlap, so keep three membership flags in the existing byte table.
  enum Role : unsigned char { inside = 1, opening = 2, closing = 4 };

  constexpr void classify(const auto& p, unsigned char* table) const {
    p.sets[body].expand(table);
    if (head < 0) return;
    p.sets[head].for_each([&](int c) { table[c] |= opening; });
    p.sets[tail].for_each([&](int c) { table[c] |= closing; });
  }

  // All bytes of the literal belong to C. Each maximal run therefore
  // contributes at most one match. Neither endpoint needs recovering.
  size_t count_runs(View s, const Bits& set) const {
    LiteralCursor cursor;
    size_t total = 0;
    for (size_t pos = 1; pos < s.size();) {
      pos = length == 3 ? cursor.next(s, pos, literal)
                        : s.find(View(literal, length), pos);
      if (pos == View::npos) break;
      if (!set.has(static_cast<unsigned char>(s[pos - 1]))) {
        ++pos;
        continue;
      }
      ++total;
      pos += length;
      while (pos < s.size() && set.has(static_cast<unsigned char>(s[pos])))
        ++pos;
      if (pos == s.size()) break;
      ++pos;
    }
    return total;
  }

  // For C+xyz, the first eligible suffix fixes the left boundary.
  // Look only inside that run for a later ending.
  std::optional<View> ending(View s, size_t start, LiteralCursor& cursor,
                             const unsigned char* classes) const {
    auto in = [&](size_t pos) {
      return classes[static_cast<unsigned char>(s.data()[pos])];
    };
    if (start >= s.size()) return {};
    for (size_t pos = start + 1; pos < s.size(); ++pos) {
      pos = cursor.next(s, pos, literal);
      if (pos == View::npos) break;
      if (head >= 0) {
        if (pos + 3 == s.size() || !(in(pos + 3) & closing)) continue;
        const auto stop = pos - std::min(pos - start, maximum);
        auto first = pos;
        while (first > stop && (in(first - 1) & inside)) --first;
        if (first > start && (in(first - 1) & opening))
          return View(s.data() + first - 1, pos + 5 - first);
        continue;
      }
      if (!in(pos - 1)) continue;
      size_t first = pos - 1;
      while (first > start && in(first - 1)) --first;
      size_t end = pos + 3, last = end;
      while (end < s.size() && in(end)) {
        if (s[end] == literal[2] && s[end - 1] == literal[1] &&
            s[end - 2] == literal[0])
          last = end + 1;
        ++end;
      }
      return View(s.data() + first, last - first);
    }
    return {};
  }

  constexpr View search(const auto& p, View s, size_t start,
                        LiteralCursor* cursor = nullptr) const {
    if (start >= s.size()) return {};
    const View needle(literal, length);
    auto in = [&](int set, size_t i) {
      return p.sets[set].has(static_cast<unsigned char>(s[i]));
    };
    if (marker >= 0) {
      if (s.size() - start < 3) return {};
      // When the body accepts exactly the complement of both delimiters,
      // consecutive delimiter positions determine the only possible span.
      // A failed closing delimiter can itself open the following field.
      if (cursor && adjacent && delimiters.b >= 0) {
        auto next = [&](size_t pos) {
          return cursor->delimiter<true>(s, pos, delimiters.a, delimiters.b);
        };
        for (size_t first = next(start); first != View::npos;) {
          auto end = next(first + 1);
          if (end == View::npos) break;
          if (end - first >= 2 && end - first - 2 <= maximum &&
              in(marker, end - 1))
            return s.substr(first, end + 1 - first);
          first = end;
        }
        return {};
      }
      for (size_t i = start + 2; i < s.size(); ++i) {
        if (!std::is_constant_evaluated()) {
          i = cursor && delimiters.b >= 0
                  ? cursor->delimiter<true>(s, i, delimiters.a, delimiters.b)
                  : delimiters.next(s, i);
          if (i == View::npos) break;
        } else if (!in(tail, i))
          continue;
        if (!in(marker, i - 1)) continue;
        size_t first = i - 1;
        while (first > start && i - 1 - first < maximum && in(body, first - 1))
          --first;
        if (first > start && in(head, first - 1))
          return s.substr(first - 1, i + 2 - first);
      }
      return {};
    }
    // Probe the final byte, then verify the complete literal. The search
    // window never extends to the left of the caller's starting position.
    if (s.size() - start < length) return {};
    for (size_t i = start + length - 1; i < s.size(); ++i) {
      i = s.find(literal[length - 1], i);
      if (i == View::npos) break;
      size_t pos = i + 1 - length;
      if (!s.substr(pos).starts_with(needle)) continue;
      if (head >= 0) {
        if (i + 1 == s.size() || !in(tail, i + 1)) continue;
        size_t first = pos;
        while (first > start && pos - first < maximum && in(body, first - 1))
          --first;
        if (first > start && in(head, first - 1))
          return s.substr(first - 1, i + 3 - first);
      } else {
        if (pos == start || !in(body, pos - 1)) continue;
        size_t first = pos - 1;
        while (first > start && in(body, first - 1)) --first;
        size_t last = i + 1;
        while (last < s.size() && in(body, last)) ++last;
        // The last occurrence in this run wins, including overlapping hits.
        auto run = s.substr(first, last - first);
        return run.substr(0, run.rfind(needle) + length);
      }
    }
    return {};
  }
};

}  // namespace rexc::detail

#pragma once
#include <optional>

#include "../scan/scan_literal.hh"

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
};

// Boolean search only. A required first byte, an optional class loop,
// a literal delimiter and a required final byte suffice when the rest
// has an assertion-free empty path. Capture saves do not affect existence.
struct Separator {
  int byte = -1;
  bool exact = false;
  Bits left, right;
  int loop = -1;
  char marker[8]{};
  unsigned length = 0;

  void build(const Program& p) {
    int pc = p.entry;
    auto skip = [&] {
      while (p.code[pc].op == Op::save) pc = p.code[pc].b;
    };
    skip();
    auto head = p.code[pc];
    if (head.op != Op::byte) return;
    left = p.sets[head.a];
    pc = head.b;
    skip();
    auto split = p.code[pc];
    if (split.op == Op::alt || split.op == Op::lazy) {
      auto body = p.code[split.a];
      if (body.op != Op::byte || body.b != pc) return;
      if (body.a != head.a) loop = body.a;
      pc = split.b;
      skip();
    }
    while (p.code[pc].op == Op::byte) {
      auto n = p.code[pc];
      pc = n.b;
      skip();
      // Follow only forward exits. Assertions and cycles need the matcher.
      int tail = pc;
      while (tail) {
        auto t = p.code[tail];
        if ((t.op != Op::save && t.op != Op::alt && t.op != Op::lazy) ||
            t.b >= tail)
          break;
        tail = t.b;
      }
      if (!tail && length) {
        right = p.sets[n.a];
        byte = static_cast<unsigned char>(marker[0]);
        // Greedy, untagged runs on each side of a disjoint separator
        // determine both endpoints without replaying the matcher.
        if (length == 1 && p.names.size() == 1 && !left.has(byte)) {
          int middle = Candidate::plus(p, p.entry);
          exact = middle > 0 && p.code[middle].op == Op::byte &&
                  Candidate::plus(p, p.code[middle].b) == 0;
        }
        return;
      }
      Interval r(p.sets[n.a]);
      if (r.lo < 0 || r.lo != r.hi || length == sizeof(marker)) return;
      // Distinct candidates must never rescan the same long class run.
      if (!length && loop >= 0 && p.sets[loop].has(r.lo)) return;
      marker[length++] = char(r.lo);
    }
  }

  bool contains(const Program& p, View s) const {
#ifdef REXC_DETAIL_NEON
    // For short records test both ends of the input with overlapping
    // loads. Only a positive block needs the exact position and neighbors.
    if (s.size() >= 16 && s.size() <= 128) {
      auto key = vdupq_n_u8(byte);
      auto block = [&](size_t offset) {
        auto v =
            vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + offset));
        return vceqq_u8(v, key);
      };
      auto ends = [&](size_t j) {
        return vorrq_u8(block(j), block(s.size() - j - 16));
      };
      auto hits = ends(0);
      if (s.size() > 32) hits = vorrq_u8(hits, ends(16));
      if (s.size() > 64) hits = vorrq_u8(hits, vorrq_u8(ends(32), ends(48)));
      if (!vmaxvq_u8(hits)) return false;
    }
#endif
    if (length > 1 || loop >= 0) {
      for (size_t i = 1; i < s.size(); ++i) {
        i = s.find(marker[0], i);
        if (i == View::npos || s.size() - i <= length) break;
        if (s.substr(i, length) != View(marker, length) ||
            !right.has(static_cast<unsigned char>(s[i + length])))
          continue;
        for (size_t j = i; j;) {
          auto c = static_cast<unsigned char>(s[--j]);
          if (left.has(c)) return true;
          if (loop < 0 || !p.sets[loop].has(c)) break;
        }
      }
      return false;
    }
    size_t stop = 0;
    return locate<false>(s, 0, stop).has_value();
  }

  template <bool Span>
  std::optional<View> locate(View s, size_t start, size_t& stop) const {
    if (s.size() - start < 3) return {};
#ifdef REXC_DETAIL_NEON
    // Search positive blocks locally until both neighbors qualify.

    auto needle = vdupq_n_u8(byte);
    auto next = [&](size_t i) {
      while (i < s.size()) {
        if (i >= stop) {
          auto block = skip_empty_blocks(s, i & ~size_t(127), needle);
          i = std::max(block, i);
          stop = block + std::min(size_t(128), s.size() - block);
        }
        while (stop - i >= 16) {
          auto eq = vceqq_u8(
              vld1q_u8(reinterpret_cast<const uint8_t*>(s.data() + i)), needle);
          auto bits = vget_lane_u64(
              vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)), 0);
          if (bits) return i + std::countr_zero(bits) / 4;
          i += 16;
        }
        for (; i < stop; ++i)
          if (s[i] == char(byte)) return i;
      }
      return View::npos;
    };
#else
    (void)stop;
#endif
    for (size_t i = start + 1; i < s.size();) {
#ifdef REXC_DETAIL_NEON
      if constexpr (Span)
        i = next(i);
      else
        i = sparse_byte(s, i, char(byte));
#elif defined(REXC_DETAIL_AVX2)
      i = Filter::sparse_single(s, i, char(byte));
#else
      i = sparse_byte(s, i, char(byte));
#endif
      if (i == View::npos || i + 1 == s.size()) break;
      if (left.has(static_cast<unsigned char>(s[i - 1])) &&
          right.has(static_cast<unsigned char>(s[i + 1]))) {
        if constexpr (!Span) return s.substr(i, 1);
        auto first = i - 1;
        while (first > start &&
               left.has(static_cast<unsigned char>(s[first - 1])))
          --first;
        auto end = i + 2;
        while (end < s.size() && right.has(static_cast<unsigned char>(s[end])))
          ++end;
        return s.substr(first, end - first);
      }
      ++i;
    }
    return {};
  }
};

// A fixed prefix followed by a repeated byte (optionally captured) and $.
// When the last prefix byte cannot be in the loop, the maximal trailing
// run determines a unique alignment, even for an unanchored search.
struct EndRun {
#ifdef REXC_DETAIL_NEON
  int low = -1;
  unsigned char span = 0;
#endif
  Bits members;
  int first = 0, length = 0;

  constexpr void build(const auto& p) {
    if (p.names.size() > 2) return;
    int pc = p.entry;
    if (p.code[pc].op == Op::begin && !p.code[pc].a) pc = p.code[pc].b;
    first = pc;
    int count = 0, last = -1;
    while (p.code[pc].op == Op::byte) {
      last = p.code[pc].a;
      pc = p.code[pc].b;
      ++count;
    }
    auto loop = p.code[pc];
    if (!count || loop.op != Op::alt || p.code[loop.b].op != Op::end ||
        p.code[loop.b].a || p.code[loop.b].b)
      return;
    auto open = p.code[loop.a];
    if (p.names.size() == 1) {
      if (open.op != Op::byte || open.b != pc) return;
      members = p.sets[open.a];
    } else {
      if (open.op != Op::save || open.a != 2) return;
      auto branch = p.code[open.b];
      if (branch.op != Op::alt) return;
      auto left = p.code[branch.a], right = p.code[branch.b];
      if (left.op != Op::byte || right.op != Op::byte || left.b != right.b)
        return;
      auto close = p.code[left.b];
      if (close.op != Op::save || close.a != 3 || close.b != pc) return;
      members = p.sets[left.a];
      for (int i = 0; i < 4; ++i) members.words[i] |= p.sets[right.a].words[i];
    }
    // With absolute anchors the prefix position is known, even when
    // its final predicate overlaps the loop. Otherwise the disjoint
    // predicates prove a unique cut by scanning from the end.
    if (first != p.entry || Candidate::disjoint(p.sets[last], members))
      length = count;
#ifdef REXC_DETAIL_NEON
    Interval r(members);
    if (r.hi >= r.lo) {
      low = r.lo;
      span = r.hi - r.lo;
    }
#endif
  }

  constexpr void match(const auto& p, View s, bool search, size_t start,
                       auto* out, View literals = {}) const {
    if (start > s.size() || s.size() - start < size_t(length)) return;
    size_t boundary = s.size();
#ifdef REXC_DETAIL_NEON
    if (!std::is_constant_evaluated() && low >= 0 && boundary > start + length) {
      // The anchored prefix can overlap the loop's alphabet. Never
      // consume the required prefix bytes.
      while (boundary - start >= 16) {
        auto v = vld1q_u8(
            reinterpret_cast<const std::uint8_t*>(s.data() + boundary - 16));
        auto hits = vcleq_u8(vsubq_u8(v, vdupq_n_u8(low)), vdupq_n_u8(span));
        auto mask = vget_lane_u64(
            vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hits), 4)), 0);
        auto n = std::countl_one(mask) / 4;
        boundary -= std::min<size_t>(n, boundary - start - length);
        if (n != 16 || boundary == start + length) break;
      }
    }
#endif
    while (boundary > start + length &&
           members.has((unsigned char)s[boundary - 1]))
      --boundary;
    size_t pos = boundary - length;
    if ((!search || first != p.entry) && pos != 0) return;
    size_t cut = boundary - literals.size();
    if (literals.size() == 2) {
      if (s[cut] != literals[0] || s[cut + 1] != literals[1]) return;
    } else if (!literals.empty() && s.substr(cut, literals.size()) != literals)
      return;
    int pc = first;
    for (size_t i = pos; i < cut; ++i) {
      auto n = p.code[pc];
      if (!p.sets[n.a].has((unsigned char)s[i])) return;
      pc = n.b;
    }
    out[0] = s.substr(pos);
    if (p.names.size() > 1 && boundary < s.size())
      out[1] = s.substr(s.size() - 1);
  }
};

// A sequence of bytes, capture tags and greedy single-byte loops/options
// needs no backtracking if every exit is unambiguous. Reject adjacent
// nullable choices and any overlap with the next required character.
struct Sequence {
  // Literal + nonempty class run + literal. Neither adjacent literal
  // byte can be in the class, so failed candidates cannot rescan a run.
  struct Separated {
    Filter filter;
    char bytes[48]{};
    unsigned left = 0, right = 0;
    size_t minimum = 0, maximum = 0;
    int body = -1;

    constexpr void build(const auto& p) {
      int pc = p.entry;
      unsigned used = 0;
      while (pc) {
        auto n = p.code[pc];
        if (n.op != Op::byte) return;
        ClassRepeat run(p, pc);
        if (run.maximum > run.minimum) {
          if (!used || body >= 0 ||
              p.sets[n.a].has((unsigned char)bytes[used - 1]))
            return;
          body = n.a;
          left = used;
          minimum = run.minimum;
          maximum = run.maximum;
          pc = run.next;
          continue;
        }
        Interval r(p.sets[n.a]);
        if (r.lo != r.hi || used >= sizeof(bytes)) return;
        if (body < 0)
          filter.add(r.lo, used);
        else if (used == left && p.sets[body].has(r.lo))
          return;
        bytes[used++] = char(r.lo);
        pc = n.b;
      }
      if (left) right = used - left;
    }

    constexpr View search(const auto& p, View s, size_t start) const {
      auto width = left + minimum + right;
      if (s.size() < width) return {};
      auto last = s.size() - width;
      for (; start <= last; ++start) {
        start = filter.next(s, start, last);
        if (start == View::npos) break;
        size_t pos = start + left;
        auto in = [&](size_t i) {
          return p.sets[body].has((unsigned char)s[i]);
        };
        if (!in(pos) ||
            (left > 1 && !s.substr(start).starts_with(View(bytes, left))))
          continue;
        auto limit = pos + std::min(maximum, s.size() - pos - right);
        do {
          ++pos;
        } while (pos < limit && in(pos));
        if (pos < start + left + minimum) continue;
        if (right == 1 ? s[pos] == bytes[left]
                       : s.substr(pos).starts_with(View(bytes + left, right)))
          return s.substr(start, pos + right - start);
      }
      return {};
    }
  } separated;

  Candidate candidate;
  EndRun end_run;
  bool valid = false;
  bool grouped = false;
  bool boundary = false;
  // A capture-only prefilter. This byte need not be the start of the match.
  int required = -1;
  // A literal following one optional byte has only two possible offsets.
  unsigned prefix = 0;
  char suffix[3]{};

  constexpr Sequence() = default;

  constexpr explicit Sequence(const auto& p) : candidate(p) {
    if (p.names.size() > inline_slots || p.straight || p.run_set >= 0) return;
    if (p.names.size() > 1) {
      // A byte loop can leave only through its exit, regardless of
      // greediness. Skip tags and such loops to find a mandatory singleton.
      int pc = p.entry;
      bool loop = false;
      for (size_t budget = p.code.size(); pc && budget; --budget) {
        auto n = p.code[pc];
        if (n.op == Op::alt || n.op == Op::lazy) {
          auto child = p.code[n.a];
          if (child.op != Op::byte || child.b != pc) break;
          loop = true;
        } else if (n.op != Op::save) {
          if (loop && n.op == Op::byte) {
            Interval r(p.sets[n.a]);
            if (r.lo == r.hi) required = r.lo;
          }
          break;
        }
        pc = n.b;
      }
    }
    end_run.build(p);
    if (end_run.length) {
      valid = true;
      return;
    }
    if (p.names.size() == 1 && candidate.first < 0 && candidate.byte >= 0) {
      separated.build(p);
      if (separated.right) {
        valid = true;
        return;
      }
    }
    unsigned saved = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (pc == p.entry && n.op == Op::boundary && candidate.first >= 0 &&
          candidate.byte >= 0) {
        boundary = true;
        continue;
      }
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size()) || size_t(n.a) >= inline_tags)
          return;
        saved |= 1u << n.a;
      }
      if (n.op == Op::byte || n.op == Op::save) continue;
      if (n.op != Op::alt && n.op != Op::lazy) return;
      auto child = p.code[n.a];
      if (child.op != Op::byte || (child.b != pc && child.b != n.b)) return;
      // Consecutive optional copies of the same byte predicate are a
      // single bounded run. No capture lies between them. The final
      // split below still has to prove its disjoint exit.
      auto tail = p.code[n.b];
      if (child.b == n.b && tail.op == n.op) {
        auto copy = p.code[tail.a];
        if (copy.op == Op::byte && copy.a == child.a && copy.b == tail.b) {
          grouped = true;
          continue;
        }
      }
      int after = n.b;
      while (p.code[after].op == Op::save) after = p.code[after].b;
      // A lazy exit can be consumed eagerly only when the next required
      // byte is disjoint. A trailing lazy loop could accept an empty prefix.
      if (!after) {
        if (n.op == Op::lazy) return;
        continue;
      }
      auto exit = p.code[after];
      if (exit.op != Op::byte ||
          !Candidate::disjoint(p.sets[child.a], p.sets[exit.a]))
        return;
    }
    // A group removed by {0} must stay unmatched.
    if (saved + 4 != (1u << (2 * p.names.size()))) return;
    valid = true;
    if (candidate.first >= 0 || candidate.byte < 0) return;
    unsigned offset = 0;
    int pc = p.entry;
    while (p.code[pc].op == Op::byte) {
      pc = p.code[pc].b;
      ++offset;
    }
    auto branch = p.code[pc];
    if (branch.op != Op::alt || p.code[branch.a].b != branch.b) return;
    pc = branch.b;
    for (char& c : suffix) {
      auto n = p.code[pc];
      if (n.op != Op::byte) return;
      Interval r(p.sets[n.a]);
      if (r.lo != r.hi) return;
      c = char(r.lo);
      pc = n.b;
    }
    prefix = offset;
  }

  [[gnu::always_inline]] constexpr size_t locate(const auto& p, View s,
                                                 size_t start) const {
    if (!prefix) return candidate.next(p, s, start);
    if (s.size() - start < prefix + 3) return View::npos;
    for (size_t pos = start + prefix; pos <= s.size() - 3;) {
      pos = s.find(suffix[0], pos);
      if (pos > s.size() - 3) break;
      if (s[pos + 1] == suffix[1] && s[pos + 2] == suffix[2]) {
        size_t base = pos - prefix;
        if (base > start && s[base - 1] == char(candidate.byte)) return base - 1;
        if (s[base] == char(candidate.byte)) return base;
      }
      ++pos;
    }
    return View::npos;
  }

  // The compiler unrolls static paths. Dynamic paths use the same operations
  // with the program counter read from the instruction stream.
  struct Cursor {
    View text;
    size_t pos;
    size_t tags[inline_tags];

    constexpr bool at_boundary() const {
      return (pos && word(static_cast<unsigned char>(text[pos - 1]))) !=
             (pos < text.size() && word(static_cast<unsigned char>(text[pos])));
    }

    [[gnu::always_inline]] constexpr bool step(const auto& p, int pc) {
      auto n = p.code[pc];
      if (n.op == Op::boundary) return at_boundary();
      if (n.op == Op::save) {
        tags[n.a] = pos;
        return true;
      }
      if (n.op == Op::byte) {
        if (pos == text.size() || !p.sets[n.a].has((unsigned char)text[pos]))
          return false;
        ++pos;
        return true;
      }
      auto child = p.code[n.a];
      while (pos < text.size() &&
             p.sets[child.a].has((unsigned char)text[pos])) {
        ++pos;
        if (child.b != pc) break;
      }
      return true;
    }

    // Lower contiguous classes and their complements to direct comparisons.
    // A literal then needs neither an indexed mask load nor a variable shift.
    // Key specializations by program and class index. GCC can conflate
    // Bits value arguments whose equal words occur in different lanes.
    template <const auto& P, int Index>
    static constexpr bool accepts(unsigned char c) {
      constexpr auto set = P.sets[Index];
      constexpr Interval r(set);
      constexpr Interval inv([] {
        auto bits = P.sets[Index];
        bits.invert();
        return bits;
      }());
      if constexpr (r.hi >= 0)
        return unsigned(c - r.lo) <= unsigned(r.hi - r.lo);
      else if constexpr (inv.hi >= 0)
        return unsigned(c - inv.lo) > unsigned(inv.hi - inv.lo);
      else
        return set.has(c);
    }

    template <const auto& P, int PC = P.entry>
    [[gnu::always_inline]] constexpr bool unroll() {
      if constexpr (PC == 0)
        return true;
      else {
        constexpr auto n = P.code[PC];
        if constexpr (n.op == Op::boundary) {
          if (!at_boundary()) return false;
        } else if constexpr (n.op == Op::save)
          tags[n.a] = pos;
        else if constexpr (n.op == Op::byte) {
          if (pos == text.size() || !accepts<P, n.a>(text[pos])) return false;
          ++pos;
        } else {
          constexpr auto child = P.code[n.a];
          while (pos < text.size() && accepts<P, child.a>(text[pos])) {
            ++pos;
            if constexpr (child.b != PC) break;
          }
        }
        return unroll<P, n.b>();
      }
    }

    constexpr bool interpret(const auto& p) {
      for (int pc = p.entry; pc; pc = p.code[pc].b)
        if (!step(p, pc)) return false;
      return true;
    }
  };

  // False asks the caller to restart with Thompson simulation. Bound the
  // total bytes inspected across failed attempts even on overlapping runs.
  [[gnu::always_inline]] constexpr bool match(const auto& p, View s, bool search,
                                              bool full, size_t start, auto* out,
                                              auto walk) const {
    if (end_run.length) {
      end_run.match(p, s, search, start, out);
      return true;
    }
    if (!valid || (search && candidate.byte < 0)) return false;
    if (start > s.size()) return true;
    if (search && separated.right) {
      auto hit = separated.search(p, s, start);
      if (!hit.empty()) out[0] = hit;
      return true;
    }
    size_t budget = s.size() - start;
    for (;;) {
      if (search) {
        start = locate(p, s, start);
        if (start == View::npos) return true;
      }
      // Every tag we read has an unconditional save on a successful path.
      // Value-initializing all 18 slots cost nine vector stores per candidate.
      Cursor c;
      c.text = s;
      c.pos = start;
      if (walk(c) && (!full || c.pos == s.size())) {
        out[0] = s.substr(start, c.pos - start);
        for (size_t i = 1; i < p.names.size(); ++i)
          out[i] = s.substr(c.tags[2 * i], c.tags[2 * i + 1] - c.tags[2 * i]);
        return true;
      }
      if (!search || start == s.size()) return true;
      if (c.pos - start > budget) return false;
      budget -= c.pos - start;
      if (candidate.first >= 0) {
        // Every later start in this run must reach the same delimiter.
        do {
          ++start;
        } while (start < s.size() &&
                 p.sets[candidate.first].has((unsigned char)s[start]));
      } else
        ++start;
    }
  }
};

}  // namespace rexc::detail

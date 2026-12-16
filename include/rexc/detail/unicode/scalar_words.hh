#pragma once
#include "../scan/delimited.hh"
#include "../scan/fixed_mask.hh"
#include "../scan/word_runs.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Two positive word boundaries enclosing a greedy, unbounded run
// select whole words. Count scalars, but report original byte offsets.
struct ScalarWords {
  size_t minimum = 0;

  void build(const detail::Program& p, const Alphabet& alphabet) {
    using detail::Op;
    if (p.names.size() != 1 || alphabet.mixed) return;
    auto head = p.code[p.entry];
    if (head.op != Op::boundary || head.a) return;
    int pc = head.b;
    if (p.code[pc].op != Op::byte) return;
    int id = p.code[pc].a;
    size_t n = 0;
    while (p.code[pc].op == Op::byte && p.code[pc].a == id) {
      ++n;
      pc = p.code[pc].b;
    }
    if (detail::Delimited::star(p, pc) != id) return;
    auto tail = p.code[p.code[pc].b];
    if (tail.op != Op::boundary || tail.a || tail.b) return;
    const auto& ranges = alphabet.sets[id].spans;
    const auto& ref = property("word", 0);
    if (std::equal(
            ranges.begin(), ranges.end(), ref.begin(), ref.end(),
            [](Interval a, Interval b) { return a.lo == b.lo && a.hi == b.hi; }))
      minimum = n;
  }

  static bool member(int c) {
    static const auto table = [] {
      std::array<bool, 2048> map{};
      for (auto r : property("word", 0)) {
        if (r.lo >= 2048) break;
        std::fill(map.begin() + r.lo, map.begin() + std::min(r.hi + 1, 2048),
                  true);
      }
      return map;
    }();
    return c >= 0 && (c < 2048 ? table[c] : word(c));
  }

  bool ascii_only(View s) const {
    if (minimum < 8 || s.size() < 32) return false;
    size_t i = 0;
    while (s.size() - i >= 32 && detail::FixedMask::ascii_block(s.data() + i))
      i += 32;
    while (i < s.size() && static_cast<unsigned char>(s[i]) < 128) ++i;
    return i == s.size();
  }

  template <class F>
  void each(View s, size_t pos, F emit, bool at_boundary = false) const {
    if (!pos && ascii_only(s)) {
      detail::WordRuns::each(s, minimum, emit);
      return;
    }
    bool skip = false;
    if (pos && !at_boundary) {
      auto left = pos - 1;
      while (left && pos - left < 4 && (s[left] & 0xc0) == 0x80) --left;
      skip = member(utf8::impl::scalar(s.substr(0, pos), left)) && left == pos;
    }
    size_t start = pos, count = 0;
    while (pos < s.size()) {
      // In an ASCII block shorter than the minimum, only the two
      // boundary runs can contribute. Carry the trailing count forward.
      if (minimum >= 16 && s.size() - pos >= 32 &&
          detail::FixedMask::ascii_block(s.data() + pos)) {
        auto bits = detail::WordRuns::mask(s.data() + pos);
        for (int half = 0; half < 2; ++half, bits >>= 16) {
          if ((bits & 65535) == 65535) {
            count += 16;
          } else {
            auto n = std::countr_one(bits);
            if (!skip && count + n >= minimum && emit(start, pos + n - start))
              return;
            skip = false;
            count = std::countl_one(bits << 16);
            start = pos + 16 - count;
          }
          pos += 16;
        }
        continue;
      }
      auto at = pos;
      int c = utf8::impl::scalar(s, pos);
      if (member(c)) {
        ++count;
      } else {
        if (!skip && count >= minimum && emit(start, at - start)) return;
        if (c < 0) pos = at + 1;
        start = pos;
        skip = false;
        count = 0;
      }
    }
    if (!skip && count >= minimum) emit(start, pos - start);
  }
};

// With positive boundaries and a predicate contained in Word, only
// complete words can match. Record the first alternative at each width.
struct WordAlternatives {
  int id = -1;
  std::array<unsigned char, 65> group{};
  std::array<bool, 2048> accepts{};

  bool build(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    auto head = p.code[p.entry];
    if (a.mixed || head.op != Op::boundary || head.a || p.names.size() > 9 ||
        p.names.size() < 2 || p.code.size() > detail::limit)
      return false;
    std::vector<int> todo{head.b};
    size_t budget = p.code.size();
    while (!todo.empty()) {
      if (!budget--) return false;
      auto open = p.code[todo.back()];
      todo.pop_back();
      if (open.op == Op::alt) {
        todo.push_back(open.b);
        todo.push_back(open.a);
        continue;
      }
      if (open.op != Op::save || open.a < 2 || (open.a & 1)) return false;
      int pc = open.b;
      size_t width = 0;
      while (p.code[pc].op == Op::byte) {
        if (++width >= group.size()) return false;
        int cur = p.code[pc].a;
        if (id < 0) id = cur;
        if (id != cur) {
          auto& x = a.sets[id].spans;
          auto& y = a.sets[cur].spans;
          if (!std::equal(x.begin(), x.end(), y.begin(), y.end(),
                          [](Interval l, Interval r) {
                            return l.lo == r.lo && l.hi == r.hi;
                          }))
            return false;
        }
        pc = p.code[pc].b;
      }
      auto close = p.code[pc];
      if (!width || close.op != Op::save || close.a != open.a + 1) return false;
      auto end = p.code[close.b];
      if (end.op != Op::boundary || end.a || end.b) return false;
      if (!group[width]) group[width] = open.a / 2;
    }
    if (id < 0) return false;
    auto words = property("word", 0);
    auto it = words.begin();
    for (auto r : a.sets[id].spans) {
      while (it != words.end() && it->hi < r.lo) ++it;
      if (it == words.end() || it->lo > r.lo || it->hi < r.hi) return false;
      if (r.lo < 2048)
        std::fill(accepts.begin() + r.lo,
                  accepts.begin() + std::min(2048, r.hi + 1), true);
    }
    return true;
  }

  detail::Capture next(const Alphabet& a, View s, size_t pos,
                       size_t& id_out) const {
    size_t start = pos, width = 0;
    bool valid = true;
    auto finish = [&](size_t end) -> detail::Capture {
      if (!valid || width >= group.size() || !group[width]) return {};
      id_out = group[width];
      return s.substr(start, end - start);
    };
    while (pos < s.size()) {
      auto at = pos;
      int c = static_cast<unsigned char>(s[pos]);
      if (c < 128)
        ++pos;
      else if (c >= 194 && c < 224 && pos + 1 < s.size() &&
               (s[pos + 1] & 192) == 128) {
        c = ((c & 31) << 6) | (s[pos + 1] & 63);
        pos += 2;
      } else
        c = utf8::impl::scalar(s, pos);
      if (c >= 0 && (c < 2048 ? accepts[c] : a.sets[id].has(c)))
        ++width;
      else if (ScalarWords::member(c))
        valid = false;
      else {
        if (auto hit = finish(at)) return hit;
        width = 0;
        valid = true;
        if (c < 0) pos = at + 1;
        start = pos;
      }
    }
    return finish(s.size());
  }
};

}  // namespace rexc::unicode::impl

#pragma once
#include "../base/util.hh"
#include "../scan/scan_keys.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// A two-byte second scalar fixes the distance between the final bytes
// of the first two scalars. The first may vary in width under folding.
// Verification checks the entire sequence, including both lead bytes.
struct ScalarChoices {
  detail::PairKeys keys;
  int heads[64];
  size_t count = 0;

  bool collect(const detail::Program& p, const Alphabet& a, int pc) {
    using namespace detail;
    if (count == base::size(heads)) return false;
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, a, n.a) && collect(p, a, n.b);
    heads[count++] = pc;
    unsigned bytes[2][4];
    int sizes[2]{};
    for (int j = 0; j < 2; ++j) {
      auto t = p.code[pc];
      if (t.op != Op::byte) return false;
      for (auto r : a.sets[t.a].spans) {
        if (r.lo < 128 || (j && r.hi >= 2048) || r.hi - r.lo + 1 > 4 - sizes[j])
          return false;
        for (int c = r.lo; c <= r.hi; ++c)
          bytes[j][sizes[j]++] = 0x80 | (c & 63);
      }
      if (!sizes[j]) return false;
      pc = t.b;
    }
    for (; pc; pc = p.code[pc].b)
      if (p.code[pc].op != Op::byte) return false;
    for (int i = 0; i < sizes[0]; ++i)
      for (int j = 0; j < sizes[1]; ++j)
        if (!keys.add(bytes[0][i], bytes[1][j])) return false;
    return true;
  }

  detail::Capture search(const detail::Program& p, const Alphabet& a, View s,
                         size_t pos) const {
    auto start = pos;
    for (++pos; pos < s.size(); ++pos) {
      pos = keys.next<2>(s, pos);
      if (pos == View::npos) break;
      auto begin = pos - 1;
      while (begin > start && pos - begin < 3 && (s[begin] & 0xc0) == 0x80)
        --begin;
      for (size_t i = 0; i < count; ++i) {
        auto end = begin;
        int pc = heads[i];
        while (pc && end < s.size() &&
               a.sets[p.code[pc].a].has(utf8::impl::scalar(s, end)))
          pc = p.code[pc].b;
        if (!pc) return s.substr(begin, end - begin);
      }
    }
    return {};
  }
};

}  // namespace rexc::unicode::impl

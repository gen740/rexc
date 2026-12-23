#pragma once
#include "../base/storage.hh"
#include "../scan/scan_keys.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// In C+ literal C+ with literal contained in C, any interior occurrence
// selects the entire run. Every branch must share that same alphabet.
struct Interior {
  int body = -1;
  static constexpr size_t capacity = 8;
  detail::PairKeyTable<capacity> keys;
  base::Text markers[capacity];
  size_t count = 0, offsets[capacity]{};

  bool collect(const detail::Program& p, const Alphabet& alphabet, int pc) {
    using namespace detail;
    if (count == base::size(markers)) return false;
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, alphabet, n.a) &&
             collect(p, alphabet, n.b);
    auto same = [&](int a, int b) {
      auto& x = alphabet.sets[a].spans;
      auto& y = alphabet.sets[b].spans;
      return same_ranges(x, y);
    };
    if (n.op != Op::byte || (body >= 0 && !same(n.a, body))) return false;
    body = n.a;
    pc = Candidate::plus(p, pc);
    if (pc <= 0) return false;
    auto& marker = markers[count++];
    while (pc && p.code[pc].op == Op::byte && Candidate::plus(p, pc) < 0) {
      auto t = p.code[pc];
      auto& spans = alphabet.sets[t.a].spans;
      if (spans.size() != 1 || spans[0].lo != spans[0].hi || spans[0].lo > 127 ||
          !alphabet.sets[body].has(spans[0].lo) || marker.size() == 64)
        return false;
      marker.push_back(char(spans[0].lo));
      pc = t.b;
    }
    if (marker.size() < 2 || Candidate::plus(p, pc) != 0 ||
        !same(body, p.code[pc].a))
      return false;
    int score = 100;
    auto& off = offsets[count - 1];
    for (size_t i = 0; i + 1 < marker.size(); ++i) {
      auto weight = letter_rank(marker[i]) + letter_rank(marker[i + 1]);
      if (weight < score) {
        off = i;
        score = weight;
      }
    }
    return keys.add(marker[off], marker[off + 1]);
  }

  detail::Capture search(const Set& set, View s, size_t start) const {
    for (size_t hit = start + 1; hit < s.size(); ++hit) {
      hit = keys.next(s, hit);
      if (hit == View::npos) break;
      for (size_t j = 0; j < count; ++j) {
        if (hit - start <= offsets[j]) continue;
        auto pos = hit - offsets[j];
        auto& m = markers[j];
        if (!s.substr(pos).starts_with(m) || pos + m.size() == s.size())
          continue;
        auto end = pos + m.size();
        if (!set.has(utf8::impl::scalar(s, end))) continue;
        size_t begin = set.run_start(s, start, pos);
        if (begin == pos) continue;
        end = set.run_end(s, end);
        return s.substr(begin, end - begin);
      }
    }
    return {};
  }
};

}  // namespace rexc::unicode::impl

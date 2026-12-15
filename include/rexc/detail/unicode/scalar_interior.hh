#pragma once
#include "../scan/scan_keys.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// In C+ literal C+ with literal contained in C, any interior occurrence
// selects the entire run. Every branch must share that same alphabet.
struct Interior {
  int body = -1;
  detail::PairKeys keys;
  std::string markers[8];
  size_t count = 0, offsets[8]{};

  bool collect(const detail::Program& p, const Alphabet& alphabet, int pc) {
    using namespace detail;
    if (count == std::size(markers)) return false;
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, alphabet, n.a) &&
             collect(p, alphabet, n.b);
    auto same = [&](int a, int b) {
      auto& x = alphabet.sets[a].spans;
      auto& y = alphabet.sets[b].spans;
      return std::equal(
          x.begin(), x.end(), y.begin(), y.end(),
          [](auto i, auto j) { return i.lo == j.lo && i.hi == j.hi; });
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
    auto previous = [&](size_t end) {
      auto i = end - 1;
      while (i > start && end - i < 4 && (s[i] & 0xc0) == 0x80) --i;
      auto k = i;
      return set.has(utf8::impl::scalar(s, k)) && k == end ? i : end;
    };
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
        size_t begin = previous(pos);
        if (begin == pos) continue;
        while (begin > start) {
          auto next = previous(begin);
          if (next == begin) break;
          begin = next;
        }
        while (end < s.size()) {
          auto next = end;
          if (!set.has(utf8::impl::scalar(s, next))) break;
          end = next;
        }
        return s.substr(begin, end - begin);
      }
    }
    return {};
  }
};

}  // namespace rexc::unicode::impl

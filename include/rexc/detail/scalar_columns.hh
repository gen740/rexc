#pragma once
#include "bidirectional.hh"
#include "fixed_mask.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Project scalar predicates onto a byte alphabet. ASCII is unchanged.
// Non-ASCII scalars encode their membership in each distinct non-ASCII
// predicate. This is exact even for intersecting or negated predicates.
struct ScalarColumns {
  detail::Program projected;
  detail::Bidirectional scanner;
  std::vector<Spans> predicates;

  static Spans high(const Set& set) {
    auto ranges = Spans(set.spans);
    while (!ranges.empty() && ranges.front().hi < 128)
      ranges = ranges.subspan(1);
    return ranges;
  }

  bool build(const detail::Program& p, const Alphabet& a) {
    if (!p.min_bytes || p.straight || p.code.size() <= detail::limit || a.mixed)
      return false;
    for (auto n : p.code)
      if (n.op == detail::Op::boundary || n.op == detail::Op::begin ||
          n.op == detail::Op::end)
        return false;
    projected.entry = p.entry;
    projected.min_bytes = p.min_bytes;
    projected.straight = false;
    projected.code = p.code;
    std::vector<int> ids(a.sets.size(), -1);
    for (auto& n : projected.code) {
      if (n.op != detail::Op::byte) continue;
      auto& id = ids[n.a];
      if (id < 0) {
        auto& set = a.sets[n.a];
        auto bits = set.ascii;
        auto ranges = high(set);
        if (!ranges.empty()) {
          size_t i = 0;
          while (i < predicates.size() &&
                 !std::equal(
                     ranges.begin(), ranges.end(), predicates[i].begin(),
                     predicates[i].end(),
                     [](Interval x, Interval y) {
                       return std::max(x.lo, 128) == std::max(y.lo, 128) &&
                              x.hi == y.hi;
                     }))
            ++i;
          if (i == 7) return false;
          if (i == predicates.size()) predicates.push_back(ranges);
          constexpr std::uint64_t stripes[] = {
              0xaaaaaaaaaaaaaaaaULL, 0xccccccccccccccccULL,
              0xf0f0f0f0f0f0f0f0ULL, 0xff00ff00ff00ff00ULL,
              0xffff0000ffff0000ULL, 0xffffffff00000000ULL};
          bits.words[2] = i == 6 ? 0 : stripes[i];
          bits.words[3] = i == 6 ? ~std::uint64_t(0) : stripes[i];
        }
        auto& sets = projected.sets;
        id = int(std::find(sets.begin(), sets.end(), bits) - sets.begin());
        if (id == int(sets.size())) sets.push_back(bits);
      }
      n.a = id;
    }
    return scanner.build(projected);
  }

  template <class F>
  size_t each(View s, F& emit) {
    // Copy only when a high byte occurs. Consecutive ASCII bytes have
    // a common offset adjustment. Endpoints arrive in increasing order.
    std::string bytes;
    std::vector<size_t> cuts;
    size_t pos = 0, base = 0;
    while (pos < s.size()) {
      if (s.size() - pos >= 32 &&
          detail::FixedMask::ascii_block(s.data() + pos)) {
        pos += 32;
        continue;
      }
      if (static_cast<unsigned char>(s[pos]) < 128) {
        ++pos;
        continue;
      }
      if (bytes.empty()) bytes.reserve(s.size());
      bytes.append(s.substr(base, pos - base));
      int value = utf8::impl::scalar(s, pos);
      if (value < 0) return 0;
      unsigned code = 128;
      for (size_t i = 0; i < predicates.size(); ++i)
        if (contains(predicates[i], value)) code |= 1u << i;
      bytes.push_back(char(code));
      while (cuts.size() < pos - bytes.size()) cuts.push_back(bytes.size());
      base = pos;
    }
    if (bytes.empty()) return scanner.each(projected, s, emit);
    bytes.append(s.substr(base));
    size_t delta = 0;
    auto original = [&](size_t index) {
      while (delta < cuts.size() && cuts[delta] <= index) ++delta;
      return index + delta;
    };
    auto translate = [&](View hit) {
      size_t a = hit.data() - bytes.data();
      size_t i = original(a);
      size_t j = original(a + hit.size());
      emit(s.substr(i, j - i));
    };
    return original(scanner.each(projected, bytes, translate));
  }
};

}  // namespace rexc::unicode::impl

#pragma once
#include "../base/storage.hh"
#include "../engine/bidirectional.hh"
#include "../scan/fixed_mask.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Project scalar predicates onto a byte alphabet. ASCII is unchanged.
// Non-ASCII scalars encode their membership in each distinct non-ASCII
// predicate. This is exact even for intersecting or negated predicates.
struct ScalarColumns {
  detail::Program projected;
  detail::Bidirectional scanner;
  base::Vec<Spans> predicates;
  // Direct projection for every non-ASCII two-byte UTF-8 scalar.
  unsigned char pairs[2048 - 128];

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
    base::Vec<int> ids(a.sets.size(), -1);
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
                 !base::equal(
                     ranges.begin(), ranges.end(), predicates[i].begin(),
                     predicates[i].end(),
                     [](Interval x, Interval y) {
                       return base::max(x.lo, 128) == base::max(y.lo, 128) &&
                              x.hi == y.hi;
                     }))
            ++i;
          if (i == 7) return false;
          if (i == predicates.size()) predicates.push_back(ranges);
          constexpr uint64_t stripes[] = {
              0xaaaaaaaaaaaaaaaaULL, 0xccccccccccccccccULL,
              0xf0f0f0f0f0f0f0f0ULL, 0xff00ff00ff00ff00ULL,
              0xffff0000ffff0000ULL, 0xffffffff00000000ULL};
          bits.words[2] = i == 6 ? 0 : stripes[i];
          bits.words[3] = i == 6 ? ~uint64_t(0) : stripes[i];
        }
        auto& sets = projected.sets;
        id = int(base::find(sets.begin(), sets.end(), bits) - sets.begin());
        if (id == int(sets.size())) sets.push_back(bits);
      }
      n.a = id;
    }
    if (!scanner.build(projected)) return false;
    base::fill_n(pairs, sizeof(pairs), 128);
    for (size_t i = 0; i < predicates.size(); ++i)
      for (auto span : predicates[i]) {
        if (span.lo >= 2048) break;
        for (int c = base::max(128, span.lo); c <= base::min(2047, span.hi); ++c)
          pairs[c - 128] |= 1u << i;
      }
    return true;
  }

  // Project once per iterator. Keep offsets rather than pointers so a
  // copied iterator can move its string without invalidating a match.
  struct Cursor {
    base::Text bytes;
    base::Vec<size_t> cuts;
    size_t start = 0, delta = 0;

    size_t original(size_t index) {
      while (delta < cuts.size() && cuts[delta] <= index) ++delta;
      return index + delta;
    }
  };

  unsigned symbol(int value) const {
    if (value >= 128 && value < 2048) return pairs[value - 128];
    unsigned code = 128;
    for (size_t i = 0; i < predicates.size(); ++i)
      if (contains(predicates[i], value)) code |= 1u << i;
    return code;
  }

  // Counts do not need byte-offset reconstruction or a growable string.
  base::Option<size_t> count(View input) {
    char bytes[512];
    if (input.size() > sizeof(bytes)) return {};
    if (detail::FixedMask::ascii_only(input))
      return scanner.count(projected, input);
    size_t size = 0;
    for (size_t i = 0; i < input.size();) {
      int c = utf8::impl::scalar(input, i);
      if (c < 0) return {};
      bytes[size++] = char(c < 128 ? c : symbol(c));
    }
    return scanner.count(projected, View(bytes, size));
  }

  bool project(View s, Cursor& cursor) const {
    auto& bytes = cursor.bytes;
    auto& cuts = cursor.cuts;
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
      if (value < 0) return false;
      bytes.push_back(char(symbol(value)));
      while (cuts.size() < pos - bytes.size()) cuts.push_back(bytes.size());
      base = pos;
    }
    if (!bytes.empty()) bytes.append(s.substr(base));
    return true;
  }

  bool next(View s, Cursor& cursor, detail::Capture& hit) {
    View input = cursor.bytes.empty() ? s : View(cursor.bytes);
    detail::Capture span;
    if (!scanner.search(projected, input, cursor.start, span)) return false;
    if (span) {
      size_t begin = span->data() - input.data();
      cursor.start = begin + span->size();
      size_t i = cursor.original(begin);
      hit = s.substr(i, cursor.original(cursor.start) - i);
    }
    return true;
  }
};

}  // namespace rexc::unicode::impl

#pragma once
#include "../base/util.hh"
#include "../scan/scan_literal.hh"
#include "scalar_block.hh"

namespace rexc::unicode::impl {

// A fixed sequence between word boundaries may have several spellings.
// For each scalar, prove that every combination of the differing bits
// is accepted. The resulting masked comparison then proves membership
// and valid UTF-8 at once. Only the two adjacent scalars need decoding.
struct ScalarLiteral {
  uint64_t value = 0, mask = 0;
  size_t width = 0;
  detail::Filter pair;
  bool left = false, right = false;

  static constexpr ScalarLiteral build(const auto& p, auto ranges,
                                       auto is_word) {
    using detail::Op;
    if (p.names.size() != 1 || p.code.size() < 3 || p.code.size() > 11)
      return {};
    int pc = p.entry;
    ScalarLiteral lit;
    if (p.code[pc].op == Op::boundary) {
      lit.left = true;
      pc = p.code[pc].b;
    } else if (p.code[1].op != Op::boundary)
      return {};
    base::Array<unsigned char, 8> values{}, masks{};
    while (pc && p.code[pc].op == Op::byte) {
      auto n = p.code[pc];
      pc = n.b;
      auto set = ranges(n.a);
      if (set.empty()) return {};
      size_t len = utf8::impl::width(set.front().lo);
      if (lit.width + len > 8 || len != utf8::impl::width(set.back().hi))
        return {};
      auto base = ScalarBlock::encode(set.front().lo, len);
      bool edge = (!lit.width && lit.left) || p.code[pc].op == Op::boundary;
      unsigned count = 0, diff = 0;
      for (auto [lo, hi] : set) {
        if (hi - lo >= 8 || (count += hi - lo + 1) > 8) return {};
        for (int c = lo; c <= hi; ++c) {
          if (edge && !is_word(c)) return {};
          diff |= base ^ ScalarBlock::encode(c, len);
        }
      }
      if (count != (1u << base::popcount(diff))) return {};
      for (size_t k = len; k; --k) {
        auto shift = 8 * (k - 1);
        values[lit.width] = (base & ~diff) >> shift;
        masks[lit.width] = ~diff >> shift;
        ++lit.width;
      }
      if (!(diff & 0xdf)) {
        lit.pair.add(base & 255, lit.width - 1);
        lit.pair.fold |= (diff & 32) != 0;
      }
    }
    if (pc && p.code[pc].op == Op::boundary && !p.code[pc].b)
      lit.right = true;
    else if (pc)
      return {};
    if (!lit.width || !(lit.left || lit.right)) return {};
    lit.value = base::bit_cast<uint64_t>(values);
    lit.mask = base::bit_cast<uint64_t>(masks);
    if (lit.pair.fold) {
      lit.pair.byte |= 32;
      if (lit.pair.second < 0) lit.pair.second = lit.pair.byte;
      lit.pair.second |= 32;
    }
    return lit;
  }

  detail::Capture search(View s, size_t pos, auto is_word) const {
    if (pos > s.size() || s.size() - pos < width) return {};
    auto last = s.size() - width;
    for (auto i = pos; i <= last; ++i) {
      if (i - pos >= 2 && pair.byte >= 0) {
        i = pair.next(s, i, last);
        if (i == View::npos) break;
      }
      uint64_t bytes = 0;
      __builtin_memcpy(&bytes, s.data() + i, s.size() - i >= 8 ? 8 : width);
      if ((bytes & mask) != value) continue;
      if (left && i && is_word(utf8::impl::previous(s, i).value)) continue;
      auto end = i + width;
      if (right && end < s.size() && is_word(utf8::impl::read(s, end))) continue;
      return s.substr(i, width);
    }
    return {};
  }
};

}  // namespace rexc::unicode::impl

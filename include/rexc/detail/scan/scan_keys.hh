#pragma once
#include "../base/util.hh"
#include "scan_alternatives.hh"

namespace rexc::detail {

// Necessary two-byte keys. Ignoring bit 5 merges ASCII case variants
// and occasionally admits extra candidates. The caller verifies every hit.
template <size_t Capacity>
struct PairKeyTable {
  Alternatives::PrefixFilter lut;
  static constexpr size_t capacity = Capacity;
  unsigned char x[capacity]{}, y[capacity]{};
  bool fold = true;
  size_t count = 0;

  bool add(unsigned a, unsigned b) {
    if (fold) {
      a |= 32;
      b |= 32;
    }
    if (count > capacity) return false;
    for (size_t i = 0; i < count; ++i)
      if (x[i] == a && y[i] == b) return true;
    if (count == capacity) {
      ++count;
      return false;
    }
    // Bucket collisions only add candidates. The trie or ordered
    // branch verifier still checks every byte before accepting.
    auto bit = 1u << (count % 8);
    for (int j = 0; j < 2; ++j) {
      auto byte = j ? b : a;
      lut.low[j][byte & 15] |= bit;
      lut.high[j][byte >> 4] |= bit;
      if (fold) lut.high[j][(byte >> 4) ^ 2] |= bit;
    }
    x[count] = a;
    y[count++] = b;
    return true;
  }

  bool active() const { return count && count <= capacity; }

  template <size_t gap = 1>
  size_t next(View s, size_t pos) const {
    if (pos >= s.size() || s.size() - pos <= gap) return View::npos;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
    if (count >= 3) {
      constexpr auto width = Alternatives::PrefixFilter::width;
      for (; s.size() - pos >= width + gap; pos += width) {
        uint8_t bits[width];
        if (auto mask = lut.candidates(s.data() + pos, bits, gap)) {
          auto lane = base::countr_zero(mask);
#ifdef REXC_DETAIL_NEON
          lane /= 4;
#endif
          return pos + lane;
        }
      }
    }
#endif
    return fold ? scan<true, gap>(s, pos) : scan<false, gap>(s, pos);
  }

  template <bool Fold, size_t gap>
  size_t scan(View s, size_t pos) const {
    if (count == 1)
      return scan_pair<false, Fold>(s, pos, s.size() - gap - 1, x[0], y[0], gap);
    if (count == 2) {
      auto at = scan_two_keys<gap, false, Fold>(
          s, pos, [&](int i, int j) { return j ? y[i] : x[i]; });
      if (at != View::npos) return at;
    }
    // Limit the lookahead of each stream when keys have unequal density.
    for (; s.size() - pos > gap;) {
      size_t stop = pos + base::min<size_t>(256, s.size() - pos - gap),
             best = stop;
      for (size_t i = 0; i < count && best > pos; ++i)
        best = base::min(
            best, scan_pair<false, Fold>(s, pos, best - 1, x[i], y[i], gap));
      if (best < stop) return best;
      pos = stop;
    }
    return View::npos;
  }
};

using PairKeys = PairKeyTable<64>;

}  // namespace rexc::detail

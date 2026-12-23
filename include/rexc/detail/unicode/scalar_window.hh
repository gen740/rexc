#pragma once
#include "../base/util.hh"
#include "../scan/scan.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Necessary UTF-8 bytes at a boundary between two nonempty scalar runs.
// This is a filter, not a UTF-8 decoder. Keep every possible lead and
// preceding final byte, even if the interval spans several encodings.
struct ScalarWindow {
  detail::Bits leads, second, prior;
  unsigned widths = 0;

  void build(const Set& set, const Set* previous) {
    build(set.spans, previous ? Spans(previous->spans) : Spans{});
  }

  constexpr void build(Spans current, Spans previous) {
    for (auto range : current) {
      int lo = range.lo;
      while (lo <= range.hi) {
        int n = utf8::impl::width(lo);
        constexpr int ends[] = {0, 127, 2047, 65535, 0x10ffff};
        int hi = base::min(range.hi, ends[n]);
        widths |= 1u << n;
        if (n == 1) {
          leads.range(lo, hi);
        } else {
          auto first = [&](int c) {
            return 256 - (256 >> n) + (c >> (6 * (n - 1)));
          };
          leads.range(first(lo), first(hi));
          if (first(lo) != first(hi)) {
            second.range(128, 191);
          } else {
            auto byte = [&](int c) { return 128 | ((c >> (6 * (n - 2))) & 63); };
            second.range(byte(lo), byte(hi));
          }
        }
        lo = hi + 1;
      }
    }
    if (!previous.empty()) {
      for (auto r : previous) {
        if (r.lo < 128) prior.range(r.lo, base::min(127, r.hi));
        if (r.hi < 128) continue;
        auto lo = base::max(r.lo, 128);
        if ((lo >> 6) != (r.hi >> 6)) {
          prior.range(128, 191);
          break;
        }
        prior.range(128 | (lo & 63), 128 | (r.hi & 63));
      }
    }
  }

  unsigned candidates(const char* p, bool before, bool repeated) const {
    auto mask = detail::ByteMask{leads}.mask(p);
    if (!mask) return 0;
    if (!(widths & 2)) mask &= detail::ByteMask{second}.mask(p) >> 1;
    if (repeated) {
      unsigned next = 0;
      for (unsigned n = 1; n <= 4; ++n)
        if (widths & (1u << n)) next |= mask >> n;
      mask &= next;
    }
    if (before && mask) mask &= detail::ByteMask{prior}.mask(p - 1);
    // Leave five bytes of lookahead for the next window.
    return mask & ((1u << 27) - 1);
  }
};

}  // namespace rexc::unicode::impl

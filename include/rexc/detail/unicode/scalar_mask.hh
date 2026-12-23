#pragma once
#include "../base/util.hh"
#include "../scan/fixed_mask.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

struct ScalarMask : detail::FixedMask {
  detail::Capture search(const Alphabet& alphabet, View s, size_t pos) const {
    Mask state = 0;
    while (pos < s.size()) {
      if (s.size() - pos >= 32 && ascii_block(s.data() + pos)) {
        auto end = pos + 32;
        do {
          state =
              ((state << 1) | 1) & masks[static_cast<unsigned char>(s[pos++])];
          if (state & accept) break;
        } while (pos != end);
      } else {
        auto byte = static_cast<unsigned char>(s[pos]);
        Mask hits = 0;
        if (byte < 128) {
          hits = masks[byte];
          ++pos;
        } else {
          auto start = pos;
          auto c = utf8::impl::scalar(s, pos);
          if (c < 0)
            pos = start + 1;
          else
            for (Mask bits = (state << 1) | 1; bits; bits &= bits - 1) {
              auto j = base::countr_zero(bits);
              if (alphabet.sets[ids[j]].has(c)) hits |= Mask{1} << j;
            }
        }
        state = ((state << 1) | 1) & hits;
      }
      if (state & accept) {
        // All these scalars were accepted, so the reverse walk cannot
        // encounter malformed data, even when the match crosses a block.
        size_t begin = pos;
        for (size_t j = 0; j < length; ++j) {
          do {
            --begin;
          } while ((s[begin] & 0xc0) == 0x80);
        }
        return s.substr(begin, pos - begin);
      }
    }
    return {};
  }
};

}  // namespace rexc::unicode::impl

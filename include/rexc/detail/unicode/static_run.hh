#pragma once
#include "../base/util.hh"
#include "../scan/scan_class.hh"
#include "scalar_block.hh"
#include "scalar_graph.hh"
#include "scalar_utf8.hh"

namespace rexc::unicode::impl {

// Uniform pages share two bitmaps. Only the pages which contain
// interval edges can introduce another bitmap.
template <size_t Pages, size_t Partial>
struct StaticIndex {
  using Id = base::conditional_t<(Partial < 254), unsigned char, uint16_t>;
  base::Array<Id, Pages> pages{};
  base::Array<detail::Bits, 2 + Partial> bits{};

  constexpr explicit StaticIndex(Spans ranges) {
    bits[1].invert();
    size_t next = 2;
    for (auto [lo, hi] : ranges) {
      for (int page = lo >> 8; page <= hi >> 8; ++page) {
        auto& id = pages[page];
        int first = base::max(0, lo - 256 * page),
            last = base::min(255, hi - 256 * page);
        if (!first && last == 255)
          id = 1;
        else {
          if (!id) id = next++;
          bits[id].range(first, last);
        }
      }
    }
  }

  bool has(unsigned cp) const {
    unsigned page = cp >> 8;
    return page < Pages && bits[pages[page]].has(cp & 255);
  }
};

constexpr size_t partial_pages(Spans spans) {
  int last = -1;
  size_t total = 0;
  for (auto [lo, hi] : spans) {
    if ((lo & 255) && (lo >> 8) != last) {
      last = lo >> 8;
      ++total;
    }
    if ((hi & 255) != 255 && (hi >> 8) != last) {
      last = hi >> 8;
      ++total;
    }
  }
  return total;
}

// Keep the block decoder out of each template instantiation. Its
// byte-level work depends only on the current predicate.
[[gnu::noinline]] inline size_t skip_block(View s, size_t pos, Spans spans,
                                           const detail::Bits& ascii,
                                           const detail::ClassRun& blocks) {
  auto ascii_end = blocks.skip_blocks(s, pos);
  if (ascii_end != pos) return ascii_end;
  auto at = pos;
  auto cp = utf8::impl::read(s, at);
  if (cp < 0) return pos;
  if (cp >= 128) {
    auto range = base::lower_bound(spans.begin(), spans.end(), cp,
                                   [](Interval r, int c) { return r.hi < c; });
    if (range == spans.end() || range->lo > cp) return pos;
    ScalarBlock block(*range, cp);
    auto end = block.skip(s, pos);
    if (end != pos) return end;
  }
  if (s.size() - pos < 512) return pos;
  ScalarAlphabet alphabet(ascii);
  auto data = reinterpret_cast<const unsigned char*>(s.data());
  at = pos;
  for (unsigned i = 0; i < 48; ++i) {
    auto before = at;
    int c = utf8::impl::read(s, at);
    if (c < 0 || !(c < 128 ? ascii.has(c) : contains(spans, c))) return before;
    if (c >= 128 && !alphabet.add(data + before, at - before)) return at;
  }
  return alphabet.skip(s, at);
}

template <Literal P, int Set>
struct StaticRun {
  static constexpr auto spans = graph<P>.intervals(Set);
  static constexpr auto& ascii = graph<P>.ascii[Set];
  static constexpr auto index = [] {
    if constexpr (spans.size() > 6)
      return StaticIndex<(spans.back().hi >> 8) + 1, partial_pages(spans)>{
          spans};
    else
      return false;
  }();
  static constexpr auto blocks = [] {
    detail::ClassRun scan;
    for (int c = 0; c < 128; ++c)
      if (ascii.has(c)) scan.masks[c & 15] |= 1u << (c >> 4);
    return scan;
  }();

  static bool has(int c) {
    if constexpr (spans.size() <= 3) {
      bool accepted = false;
      for (auto [lo, hi] : spans)
        accepted |= unsigned(c - lo) <= unsigned(hi - lo);
      return accepted;
    }
    if constexpr (spans.size() > 6) return index.has(c);
    if (c < 128) return c >= 0 && ascii.has(c);
    return contains(spans, c);
  }

  [[gnu::noinline]] static size_t skip(View s, size_t pos) {
    if constexpr (spans.back().lo <= 128 && spans.back().hi == 0x10ffff) {
      static constexpr auto wide = [] {
        Utf8Run r;
        for (int c = 0; c < 128; ++c)
          if (!ascii.has(c)) r.reject.set(c);
        return r;
      }();
      return wide.skip(s, pos);
    }
    return skip_block(s, pos, spans, ascii, blocks);
  }

  static constexpr bool word_subset() {
    auto it = word_ranges.begin();
    for (auto range : spans) {
      while (it != word_ranges.end() && it->hi < range.lo) ++it;
      if (it == word_ranges.end() || it->lo > range.lo || it->hi < range.hi)
        return false;
    }
    return true;
  }

  template <size_t Min, bool Words>
  static size_t count(View text) {
    size_t n = 0, total = 0;
    bool start = true;
    for (size_t pos = 0; pos < text.size();) {
      auto cp = utf8::impl::read(text, pos);
      if (has(cp))
        ++n;
      else {
        bool separator = true;
        if constexpr (Words) {
          static constexpr StaticIndex<(word_ranges.back().hi >> 8) + 1,
                                       partial_pages(word_ranges)>
              words{word_ranges};
          separator = cp < 128 ? cp < 0 || !detail::word(cp) : !words.has(cp);
        }
        total += n >= Min && start && separator;
        n = 0;
        start = separator;
      }
    }
    return total + (n >= Min && start);
  }

  [[gnu::always_inline]] static int read(View s, size_t& pos) {
    if constexpr (base::little_endian && !spans.empty() &&
                  spans.front().lo >= 2048) {
      if (s.size() - pos >= 4) {
        auto cp = utf8::impl::three(s.data() + pos);
        if (cp >= 0) {
          pos += 3;
          return cp;
        }
      }
    }
    return utf8::impl::read(s, pos);
  }

  template <size_t Min, size_t Max, bool Blocks = true>
  static bool consume(View s, size_t& pos) {
    if constexpr (spans.size() == 1 && spans[0].hi < 128) {
      if (s.size() - pos < Min) {
        pos = s.size();
        return false;
      }
      for (size_t i = 0; i < Min; ++i)
        if (!has(static_cast<unsigned char>(s[pos++]))) return false;
      if constexpr (Min < Max) {
        if constexpr (Max == View::npos && Blocks)
          pos = blocks.skip_blocks(s, pos);
        for (size_t i = Min; i < Max && pos < s.size() &&
                             has(static_cast<unsigned char>(s[pos]));
             ++i)
          ++pos;
      }
      return true;
    }
    if constexpr (spans.size() == 1 && spans[0].lo == spans[0].hi && Min == 1 &&
                  Max == 1) {
      constexpr auto cp = spans[0].lo;
      constexpr auto len = utf8::impl::width(cp);
      constexpr auto encoded = ScalarBlock::encode(cp, len);
      if (s.size() - pos < len) return false;
      for (size_t j = len; j; --j)
        if (s[pos++] != char(encoded >> (8 * (j - 1)))) return false;
      return true;
    }
    for (size_t i = 0; i < Min; ++i) {
      if (pos == s.size() || !has(read(s, pos))) return false;
    }
    if constexpr (Min < Max) {
      if constexpr (Blocks && Max == View::npos) {
        if (s.size() - pos >= 128) {
          for (unsigned i = 0; i < 12; ++i) {
            auto next = pos;
            if (!has(read(s, next))) return true;
            pos = next;
          }
          pos = skip(s, pos);
        }
      }
      for (size_t i = Min; i < Max && pos < s.size(); ++i) {
        auto next = pos;
        if (!has(read(s, next))) break;
        pos = next;
      }
    }
    return true;
  }
};

}  // namespace rexc::unicode::impl

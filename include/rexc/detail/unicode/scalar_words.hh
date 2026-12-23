#pragma once
#include "../base/storage.hh"
#include "../scan/delimited.hh"
#include "../scan/fixed_mask.hh"
#include "../scan/word_runs.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

inline bool word_subset(Spans ranges) {
  const auto& words = word_ranges;
  auto it = words.begin();
  for (auto r : ranges) {
    while (it != words.end() && it->hi < r.lo) ++it;
    if (it == words.end() || it->lo > r.lo || it->hi < r.hi) return false;
  }
  return true;
}

// Two positive word boundaries enclosing a greedy, unbounded run
// select whole words. Count scalars, but report original byte offsets.
struct ScalarWords {
  size_t minimum = 0;

  struct Subset {
    detail::Bits ascii;
    ScalarIndex index;
  };

  base::Box<Subset> subset;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSE2)
  uint32_t complete = 0;
#endif

  void build(const detail::Program& p, const Alphabet& alphabet) {
    using detail::Op;
    if (p.names.size() != 1 || alphabet.mixed) return;
    auto head = p.code[p.entry];
    if (head.op != Op::boundary || head.a) return;
    int pc = head.b;
    if (p.code[pc].op != Op::byte) return;
    int id = p.code[pc].a;
    size_t n = 0;
    while (p.code[pc].op == Op::byte && p.code[pc].a == id) {
      ++n;
      pc = p.code[pc].b;
    }
    if (detail::Delimited::star(p, pc) != id) return;
    auto tail = p.code[p.code[pc].b];
    if (tail.op != Op::boundary || tail.a || tail.b) return;
    const auto& ranges = alphabet.sets[id].spans;
    const auto& ref = word_ranges;
    if (!same_ranges(ranges, ref)) {
      if (!word_subset(ranges)) return;
      subset = base::make_box<Subset>();
      subset->ascii = alphabet.sets[id].ascii;
      subset->index.build(ranges);
      minimum = n;
      return;
    }
    minimum = n;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSE2)
    if (minimum < 8) {
      static constexpr auto blocks = [] {
        uint32_t mask = 0;
        for (auto r : word_ranges) {
          if (r.lo >= 2048) break;
          for (int lead = 2; lead < 32; lead += 2)
            if (r.lo <= lead * 64 && r.hi >= lead * 64 + 127) mask |= 3u << lead;
        }
        return mask;
      }();
      complete = blocks;
    }
#endif
  }

  static bool member(int c) {
    alignas(detail::table_alignment) static constexpr auto table = [] {
      base::Array<bool, 2048> map{};
      for (auto r : word_ranges) {
        if (r.lo >= 2048) break;
        base::fill(map.begin() + r.lo, map.begin() + base::min(r.hi + 1, 2048),
                   true);
      }
      return map;
    }();
    return c >= 0 && (c < 2048 ? table[c] : word(c));
  }

  // A run of at least 24 scalars contains at least 24 bytes above
  // ASCII space. At least 12 of them share one 32-byte block. Overlap
  // the tail so that the final partial block is checked as well.
  bool possible_run(View s) const {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (minimum < 24) return true;
    // When fewer than two minimum-width windows fit, every possible
    // match must cover their intersection.
    if (s.size() < minimum) return false;
    if (s.size() - minimum <= minimum - 8) {
      auto p = s.data() + minimum - 8;
      uint64_t v;
      __builtin_memcpy(&v, p, 8);
      if ((v - 0x2121212121212121ULL) & ~v & 0x8080808080808080ULL) return false;
      if (s.size() < 32) return true;
    }
    for (size_t i = 0;; i = base::min(i + 32, s.size() - 32)) {
#ifdef REXC_DETAIL_AVX2
      auto v =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s.data() + i));
      auto space = _mm256_set1_epi8(32);
      auto gaps = _mm256_cmpeq_epi8(_mm256_min_epu8(v, space), v);
      unsigned run = ~unsigned(_mm256_movemask_epi8(gaps));
      run &= run >> 1;
      run &= run >> 2;
      if (run & (run >> 4) & (run >> 8)) return true;
#else
      // Any 24-byte span contains a complete aligned eight-byte lane.
      auto p = reinterpret_cast<const uint8_t*>(s.data() + i);
      auto a = vpminq_u8(vld1q_u8(p), vld1q_u8(p + 16));
      auto b = vpminq_u8(a, a);
      if (vmaxvq_u8(vpminq_u8(b, b)) > 32) return true;
#endif
      if (s.size() - i == 32) return false;
    }
#else
    (void)s;
    return true;
#endif
  }

  bool ascii_only(View s) const {
    return !subset && minimum >= 8 && s.size() >= 32 &&
           detail::FixedMask::ascii_only(s);
  }

  template <class F>
  void each(View s, size_t pos, F emit, bool at_boundary = false) const {
    if (!subset && !pos && ascii_only(s)) {
      detail::WordRuns::each(s, minimum, emit);
      return;
    }
    bool skip = false;
    if (pos && !at_boundary) skip = member(utf8::impl::previous(s, pos).value);
    size_t start = pos, count = 0;
    if (subset) {
      // Any other word character, including a digit or a combining
      // mark, invalidates the whole word. It cannot start a new one.
      while (pos < s.size()) {
        auto at = pos;
        int c = utf8::impl::read(s, pos);
        if (unsigned(c) < 128 ? subset->ascii.has(c) : subset->index.has(c))
          ++count;
        else if (member(c))
          skip = true;
        else {
          if (!skip && count >= minimum && emit(start, at - start)) return;
          skip = false;
          start = pos;
          count = 0;
        }
      }
      if (!skip && count >= minimum) emit(start, pos - start);
      return;
    }
    while (pos < s.size()) {
      // In an ASCII block shorter than the minimum, only the two
      // boundary runs can contribute. Carry the trailing count forward.
      if (minimum >= 16 && s.size() - pos >= 32 &&
          detail::FixedMask::ascii_block(s.data() + pos)) {
        auto bits = detail::WordRuns::mask(s.data() + pos);
        for (int half = 0; half < 2; ++half, bits >>= 16) {
          if ((bits & 65535) == 65535) {
            count += 16;
          } else {
            auto n = base::countr_one(bits);
            if (!skip && count + n >= minimum && emit(start, pos + n - start))
              return;
            skip = false;
            count = base::countl_one(bits << 16);
            start = pos + 16 - count;
          }
          pos += 16;
        }
        continue;
      }
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSE2)
      auto lead = static_cast<unsigned char>(s[pos]);
      if (minimum < 8 && lead >= 194 && lead < 224 &&
          ((complete >> (lead - 192)) & 1)) {
        if (s.size() - pos >= 8) {
          // Each pair of lead bytes covers 128 word scalars. Check both
          // bytes of four encodings at once and consume only the complete
          // leading pairs. Unmatched bytes go through the normal decoder.
          uint64_t block;
          __builtin_memcpy(&block, s.data() + pos, sizeof block);
          const auto key = (0x8000u | (lead & ~1u)) * 0x0001000100010001ULL;
          auto different = (block ^ key) & 0xc0fec0fec0fec0feULL;
          auto run = base::countr_zero(different) / 16;
          if (run) {
            count += run;
            pos += run * 2;
            continue;
          }
        }
      }
#endif
      auto at = pos;
      int c = utf8::impl::scalar(s, pos);
      if (member(c)) {
        ++count;
      } else {
        if (!skip && count >= minimum && emit(start, at - start)) return;
        if (c < 0) pos = at + 1;
        start = pos;
        skip = false;
        count = 0;
      }
    }
    if (!skip && count >= minimum) emit(start, pos - start);
  }

  detail::Capture next(View s, size_t pos, bool at_boundary = false) const {
    detail::Capture hit;
    each(
        s, pos,
        [&](size_t at, size_t len) {
          hit = s.substr(at, len);
          return true;
        },
        at_boundary);
    return hit;
  }
};

// With positive boundaries and a predicate contained in Word, only
// complete words can match. Record the first alternative at each width.
struct WordAlternatives {
  int id = -1;
  base::Array<unsigned char, 65> group{};
  base::Array<bool, 2048> accepts{};

  bool build(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    auto head = p.code[p.entry];
    if (a.mixed || head.op != Op::boundary || head.a ||
        p.names.size() > detail::inline_slots || p.names.size() < 2 ||
        p.code.size() > detail::limit)
      return false;
    base::Vec<int> todo = base::Vec<int>::one(head.b);
    size_t budget = p.code.size();
    while (!todo.empty()) {
      if (!budget--) return false;
      auto open = p.code[todo.back()];
      todo.pop_back();
      if (open.op == Op::alt) {
        todo.push_back(open.b);
        todo.push_back(open.a);
        continue;
      }
      if (open.op != Op::save || open.a < 2 || (open.a & 1)) return false;
      int pc = open.b;
      size_t width = 0;
      while (p.code[pc].op == Op::byte) {
        if (++width >= group.size()) return false;
        int cur = p.code[pc].a;
        if (id < 0) id = cur;
        if (id != cur) {
          auto& x = a.sets[id].spans;
          auto& y = a.sets[cur].spans;
          if (!same_ranges(x, y)) return false;
        }
        pc = p.code[pc].b;
      }
      auto close = p.code[pc];
      if (!width || close.op != Op::save || close.a != open.a + 1) return false;
      auto end = p.code[close.b];
      if (end.op != Op::boundary || end.a || end.b) return false;
      if (!group[width]) group[width] = open.a / 2;
    }
    if (id < 0) return false;
    if (!word_subset(a.sets[id].spans)) return false;
    for (auto r : a.sets[id].spans) {
      if (r.lo < 2048)
        base::fill(accepts.begin() + r.lo,
                   accepts.begin() + base::min(2048, r.hi + 1), true);
    }
    return true;
  }

  detail::Capture next(const Alphabet& a, View s, size_t pos,
                       size_t& id_out) const {
    size_t start = pos, width = 0;
    bool valid = true;
    auto finish = [&](size_t end) -> detail::Capture {
      if (!valid || width >= group.size() || !group[width]) return {};
      id_out = group[width];
      return s.substr(start, end - start);
    };
    while (pos < s.size()) {
      auto at = pos;
      int c = static_cast<unsigned char>(s[pos]);
      if (c < 128)
        ++pos;
      else if (c >= 194 && c < 224 && pos + 1 < s.size() &&
               (s[pos + 1] & 192) == 128) {
        c = ((c & 31) << 6) | (s[pos + 1] & 63);
        pos += 2;
      } else
        c = utf8::impl::scalar(s, pos);
      if (c >= 0 && (c < 2048 ? accepts[c] : a.sets[id].has(c)))
        ++width;
      else if (ScalarWords::member(c))
        valid = false;
      else {
        if (auto hit = finish(at)) return hit;
        width = 0;
        valid = true;
        if (c < 0) pos = at + 1;
        start = pos;
      }
    }
    return finish(s.size());
  }
};

}  // namespace rexc::unicode::impl

#pragma once
#include "../base/util.hh"
#include "../compiler/compiler.hh"
#include "../scan/scan_literal.hh"

namespace rexc::detail {

// The complete plan is bounded. Its capture slots describe offsets in the
// input, so no register file is needed when executing the generated code.
struct Direct {
  struct Range {
    unsigned char lo, hi;

    bool has(unsigned char c) const {
      return unsigned(c - lo) <= unsigned(hi - lo);
    }
  };

  static constexpr size_t capacity = 64;
  // Fixed offsets count consuming instructions. Input positions in
  // variable-length matches still use size_t.
  static_assert(capacity < UINT16_MAX && program_limit < UINT16_MAX);
  using Offsets = base::Array<uint16_t, inline_tags>;
  Range ranges[capacity]{};
  size_t length = 0;
  bool begin = false, end = false, active = false, run = false;

  // A miss means "use the general compiler", including for syntax errors.
  bool parse(Compiler& c, Filter& filter, Offsets& offsets) {
    int stack[63];
    size_t depth = 0;
    begin = c.take('^');
    while (c.peek() != -1) {
      auto ch = static_cast<unsigned char>(c.peek());
      if (ordinary_byte[ch] &&
          (c.pos + 1 == c.pattern.size() ||
           View("*+?{").find(c.pattern[c.pos + 1]) == View::npos)) {
        if (length == capacity) return false;
        filter.add(ch, length);
        ranges[length++] = {ch, ch};
        ++c.pos;
        continue;
      }
      auto rest = c.pattern.substr(c.pos);
      if (rest.starts_with(R"(\b)") ||
          (rest.starts_with("(?") && !rest.starts_with("(?:") &&
           !rest.starts_with("(?<") && !rest.starts_with("(?P<")))
        return false;
      if (c.take('(')) {
        if (depth >= base::size(stack)) return false;
        int id = c.open_group();
        if (size_t(id) >= offsets.size() / 2) return false;
        if (id) offsets[2 * id] = uint16_t(length);
        stack[depth++] = id;
        continue;
      }
      if (c.take(')')) {
        if (!depth) return false;
        int id = stack[--depth];
        if (id) offsets[2 * id + 1] = uint16_t(length);
        continue;
      }
      if (c.take('$')) {
        if (c.peek() != -1) return false;
        end = true;
        break;
      }
      if (View("|^*+?{}").find(char(c.peek())) != View::npos) return false;
      Interval r(c.byte_set());
      if (r.hi < 0) return false;
      Range byte{static_cast<unsigned char>(r.lo),
                 static_cast<unsigned char>(r.hi)};
      if (!depth && !begin && !length && c.p.names.size() == 1 &&
          c.pos + 1 == c.pattern.size() &&
          (c.peek() == '*' || c.peek() == '+')) {
        run = true;
        length = c.peek() == '+';
        ranges[0] = byte;
        active = true;
        return true;
      }
      size_t repeat = 1;
      if (c.take('{')) {
        repeat = c.number();
        if (!c.take('}')) return false;
      }
      if (length > base::size(ranges) || repeat > base::size(ranges) - length)
        return false;
      if (repeat && r.lo == r.hi)
        filter.add(r.lo, length);
      else
        filter.add_range(r.lo, r.hi, length, repeat);
      for (size_t i = 0; i < repeat; ++i) ranges[length++] = byte;
    }
    finish_filter(filter);
    active = depth == 0;
    return active;
  }

  void finish_filter(Filter& filter) const {
    // Prefer a distinct last byte to a long uniform prefix.
    if (length >= 4 && filter.offset == 0 && filter.byte >= 0 &&
        ranges[1].lo == filter.byte && ranges[1].hi == filter.byte &&
        ranges[length - 1].lo == ranges[length - 1].hi &&
        ranges[length - 1].lo != filter.byte)
      filter = {ranges[length - 1].lo, length - 1};
  }

#ifdef REXC_DETAIL_AVX2
  // Each packed pair is a lower and upper bound. Widen the input to
  // unsigned bytes in signed 16-bit lanes before comparing both bounds.
  bool matches_packet(const char* s) const {
    static_assert(sizeof(Range) == 2);
    auto outside = [&](size_t i) {
      auto pairs =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(ranges + i));
      auto lo = _mm256_and_si256(pairs, _mm256_set1_epi16(255));
      auto hi = _mm256_srli_epi16(pairs, 8);
      auto bytes = _mm256_cvtepu8_epi16(
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + i)));
      return _mm256_or_si256(_mm256_cmpgt_epi16(lo, bytes),
                             _mm256_cmpgt_epi16(bytes, hi));
    };
    // The overlapping last packet avoids a separate scalar tail.
    return !_mm256_movemask_epi8(
        _mm256_or_si256(outside(0), outside(length - 16)));
  }

  [[gnu::noinline]] bool verify(View hit, auto fn) const {
    if (length >= 16 && length <= 32) return matches_packet(hit.data());
    return fn ? fn(hit.data(), hit.size()) : test(hit);
  }
#endif

  bool test(View s) const {
    if (run) {
      if (s.size() < length) return false;
      for (unsigned char c : s)
        if (!ranges[0].has(c)) return false;
      return true;
    }
    if (s.size() != length) return false;
    for (size_t i = 0; i < length; ++i) {
      auto [lo, hi] = ranges[i];
      if (unsigned(static_cast<unsigned char>(s[i]) - lo) > unsigned(hi - lo))
        return false;
    }
    return true;
  }
};

}  // namespace rexc::detail

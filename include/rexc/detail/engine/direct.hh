#pragma once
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
  Range ranges[capacity]{};
  size_t length = 0;
  bool begin = false, end = false, active = false, run = false;

  // A miss means "use the general compiler", including for syntax errors.
  // Limit the source length so even two syntax nodes per character fit
  // the same tree budget as the general compiler.
  bool parse(Compiler& c, Filter& filter,
             std::array<size_t, inline_tags>& offsets) {
    if (c.pattern.size() > 120 || c.pattern.starts_with("(?i)")) return false;
    int stack[63];
    size_t depth = 0;
    begin = c.take('^');
    while (c.peek() != -1) {
      auto ch = static_cast<unsigned char>(c.peek());
      if (Compiler::ordinary[ch] &&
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
        if (depth >= std::size(stack)) return false;
        int id = c.open_group();
        if (size_t(id) >= offsets.size() / 2) return false;
        if (id) offsets[2 * id] = length;
        stack[depth++] = id;
        continue;
      }
      if (c.take(')')) {
        if (!depth) return false;
        int id = stack[--depth];
        if (id) offsets[2 * id + 1] = length;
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
      if (length > std::size(ranges) || repeat > std::size(ranges) - length)
        return false;
      if (repeat && r.lo == r.hi)
        filter.add(r.lo, length);
      else
        filter.add_range(r.lo, r.hi, length, repeat);
      for (size_t i = 0; i < repeat; ++i) ranges[length++] = byte;
    }
    // Prefer a distinct last byte to a long uniform prefix.
    if (length >= 4 && filter.offset == 0 && filter.byte >= 0 &&
        ranges[1].lo == filter.byte && ranges[1].hi == filter.byte &&
        ranges[length - 1].lo == ranges[length - 1].hi &&
        ranges[length - 1].lo != filter.byte)
      filter = {ranges[length - 1].lo, length - 1};
    active = depth == 0;
    return active;
  }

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

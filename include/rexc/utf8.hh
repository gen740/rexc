#pragma once

#include "rexc.hh"

namespace rexc::utf8 {
namespace impl {

using detail::View;
using std::size_t;

// Decode a scalar, rejecting overlong sequences, surrogates and truncation.
constexpr int scalar(View s, size_t& pos) {
  unsigned c = static_cast<unsigned char>(s[pos++]);
  if (c < 128) return int(c);
  if (c < 194 || c > 244) return -1;
  unsigned count = c < 224 ? 1 : c < 240 ? 2 : 3;
  unsigned code = c & (63u >> count);
  for (unsigned i = 0; i < count; ++i) {
    if (pos == s.size()) return -1;
    c = static_cast<unsigned char>(s[pos++]);
    if ((c & 192) != 128) return -1;
    code = code * 64 + (c & 63);
  }
  return (count == 2 && code < 2048) || (count == 3 && code < 65536) ||
                 (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff
             ? -1
             : int(code);
}

constexpr bool valid(View s) {
  for (size_t i = 0; i < s.size();)
    if (scalar(s, i) < 0) return false;
  return true;
}

constexpr size_t boundary(View s, size_t i) {
  while (i < s.size() && (static_cast<unsigned char>(s[i]) & 192) == 128) ++i;
  return i;
}

struct Lower {
  View source;
  size_t pos = 0;
  std::vector<char> bytes{};
  std::vector<size_t> offsets{};
  size_t origin = 0;

  constexpr void put(char c) {
    if (bytes.size() >= 16384) throw Error{origin, "UTF-8 expansion too large"};
    bytes.push_back(c);
    offsets.push_back(origin);
  }

  constexpr void emit(View s) {
    for (char c : s) put(c);
  }

  constexpr void byte(int value) {
    constexpr View hex = "0123456789abcdef";
    emit("\\x");
    put(hex[value >> 4]);
    put(hex[value & 15]);
  }

  constexpr void interval(int lo, int hi) {
    if (lo == hi) return byte(lo);
    put('[');
    byte(lo);
    put('-');
    byte(hi);
    put(']');
  }

  constexpr int read() {
    auto at = pos;
    int c = scalar(source, pos);
    if (c < 0) throw Error{at, "invalid UTF-8 pattern"};
    return c;
  }

  // On validated input, continuation bytes cannot start a match. Split
  // each scalar interval at UTF-8 length boundaries and base-64 carries.
  bool first = true;

  constexpr void branch() {
    if (!first) put('|');
    first = false;
  }

  constexpr void range(int lo, int hi) {
    constexpr int ends[] = {127, 2047, 65535, 0x10ffff};
    constexpr int lead[] = {0, 192, 224, 240};
    constexpr int minimum[] = {0, 194, 224, 240};
    for (int n = 0; n < 4 && lo <= hi; ++n) {
      int last = std::min(hi, ends[n]);
      if (lo > last) continue;
      if (n && lo == (n == 1 ? 128 : ends[n - 1] + 1) && last == ends[n]) {
        branch();
        interval(minimum[n], lead[n] + (last >> (6 * n)));
        for (int j = 0; j < n; ++j) interval(128, 191);
        lo = last + 1;
        continue;
      }
      while (lo <= last) {
        int k = 0;
        while (k < n && !(lo & ((1 << (6 * (k + 1))) - 1)) &&
               (1 << (6 * (k + 1))) <= last - lo + 1)
          ++k;
        int step = 1 << (6 * k);
        int count = (last - lo + 1) / step;
        if (k < n) count = std::min(count, 64 - ((lo / step) & 63));
        branch();
        for (int j = n; j >= 0; --j) {
          int b =
              j == n ? lead[n] + (lo >> (6 * j)) : 128 + ((lo >> (6 * j)) & 63);
          if (j < k)
            interval(128, 191);
          else
            interval(b, b + (j == k ? count - 1 : 0));
        }
        lo += step * count;
      }
    }
  }

  constexpr int character() {
    if (pos == source.size()) throw Error{origin, "incomplete character class"};
    if (source[pos] != '\\') return read();
    if (pos + 1 < source.size() &&
        static_cast<unsigned char>(source[pos + 1]) >= 128)
      throw Error{pos, "unsupported UTF-8 escape"};
    detail::Compiler c{source};
    c.pos = pos;
    detail::Bits set;
    auto value = c.character(set);
    if (value < 0) throw Error{pos, "set escape inside UTF-8 class"};
    pos = c.pos;
    return value;
  }

  constexpr void bracket() {
    bool negate = pos < source.size() && source[pos] == '^';
    if (negate) ++pos;
    std::vector<std::pair<int, int>> ranges;
    while (pos < source.size() && (ranges.empty() || source[pos] != ']')) {
      if (source.substr(pos, 2) == "[:")
        throw Error{pos, "unsupported UTF-8 named class"};
      int a = character(), b = a;
      if (pos + 1 < source.size() && source[pos] == '-' &&
          source[pos + 1] != ']') {
        ++pos;
        b = character();
        if (b < a) throw Error{pos, "invalid range"};
      }
      if (ranges.size() == 256) throw Error{origin, "too many UTF-8 ranges"};
      ranges.emplace_back(a, b);
    }
    if (pos == source.size()) throw Error{origin, "unclosed UTF-8 class"};
    ++pos;
    std::sort(ranges.begin(), ranges.end());
    int cursor = 0;
    for (auto [a, b] : ranges) {
      if (negate)
        range(cursor, a - 1);
      else
        range(std::max(cursor, a), b);
      cursor = std::max(cursor, b + 1);
    }
    if (negate) range(cursor, 0x10ffff);
    if (first) emit(R"([^\x00-\xff])");
  }

  constexpr void build() {
    while (pos < source.size()) {
      origin = pos;
      unsigned char c = source[pos];
      if (c == '(' && source.substr(pos, 3) == "(?i")
        throw Error{pos, "UTF-8 mode does not support inline folding"};
      if (c == '\\') {
        ++pos;
        if (pos == source.size()) throw Error{origin, "trailing escape"};
        char e = source[pos++];
        if (e == 'x') {
          pos = origin;
          int v = character();
          emit("(?:");
          first = true;
          range(v, v);
          put(')');
        } else if (e == 'D' || e == 'S' || e == 'W') {
          emit("(?:[^");
          put('\\');
          put(char(e + 32));
          emit(R"(\x80-\xff]|)");
          first = true;
          range(128, 0x10ffff);
          put(')');
        } else {
          if (static_cast<unsigned char>(e) >= 128 || e == 'p' || e == 'P')
            throw Error{origin, "unsupported UTF-8 escape"};
          put('\\');
          put(e);
        }
      } else if (c == '.' || c == '[' || c >= 128) {
        emit("(?:");
        first = true;
        if (c == '.') {
          ++pos;
          range(0, 9);
          range(11, 0x10ffff);
        } else if (c == '[') {
          ++pos;
          bracket();
        } else {
          int v = read();
          range(v, v);
        }
        put(')');
      } else {
        put(char(c));
        ++pos;
      }
    }
  }
};

template <Literal P>
consteval auto lower() {
  constexpr auto n = [] {
    Lower b{P.view()};
    b.build();
    return b.bytes.size();
  }();
  char text[n + 1]{};
  Lower b{P.view()};
  b.build();
  std::copy(b.bytes.begin(), b.bytes.end(), text);
  return Literal{text};
}

template <class R>
struct All {
  R re;
  View text;
  using Match = decltype(re.match(text));

  struct Iterator {
    using value_type = Match;
    using difference_type = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;
    const All* range;
    Match current;

    constexpr const Match& operator*() const { return current; }

    constexpr bool operator==(std::default_sentinel_t) const { return !current; }

    constexpr Iterator& operator++() {
      auto v = current.view(), s = range->text;
      size_t end = s.empty() ? 0 : size_t(v.data() - s.data()) + v.size();
      if (v.empty() && end == s.size())
        current = {};
      else
        current = range->re.search_from(s, boundary(s, end + v.empty()));
      return *this;
    }

    constexpr void operator++(int) { ++*this; }
  };

  constexpr Iterator begin() const {
    return {this, valid(text) ? re.search(text) : Match{}};
  }

  constexpr std::default_sentinel_t end() const { return {}; }
};

template <class R>
class Expression {
  R re;
  using Match = decltype(re.match(View{}));

 public:
  constexpr explicit Expression(R r) : re(std::move(r)) {}

  constexpr Match match(View s) const {
    return valid(s) ? re.match(s) : Match{};
  }

  constexpr Match prefix(View s) const {
    return valid(s) ? re.prefix(s) : Match{};
  }

  constexpr Match search(View s) const { return search_from(s, 0); }

  constexpr Match search_from(View s, size_t i) const {
    return i <= s.size() && valid(s) ? re.search_from(s, boundary(s, i))
                                     : Match{};
  }

  constexpr bool test(View s) const { return valid(s) && re.test(s); }

  constexpr bool operator()(View s) const { return test(s); }

  constexpr auto find_all(View s) const { return All<R>{re, s}; }

  constexpr size_t capture_count() const { return re.capture_count(); }
};

}  // namespace impl

template <Literal P>
inline constexpr auto regex = impl::Expression{rexc::regex<impl::lower<P>()>};

using Regex = impl::Expression<rexc::Regex>;

struct Result {
  std::optional<Regex> value;
  Error failure{};

  explicit operator bool() const { return value.has_value(); }

  const Regex& operator*() const { return value.value(); }

  const Regex* operator->() const { return &value.value(); }

  Error error() const { return failure; }
};

inline Result compile(std::string_view pattern,
                      Backend backend = Backend::automatic) {
  impl::Lower b{pattern};
  try {
    b.build();
  } catch (Error e) {
    return {{}, e};
  }
  b.bytes.push_back(0);
  auto r = rexc::compile({b.bytes.data(), b.bytes.size() - 1}, backend);
  if (!r) {
    auto e = r.error();
    e.offset =
        e.offset < b.offsets.size() ? b.offsets[e.offset] : pattern.size();
    return {{}, e};
  }
  return {Regex{*r}, {}};
}

}  // namespace rexc::utf8

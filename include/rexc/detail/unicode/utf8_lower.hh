#pragma once
#include "../base/storage.hh"
#include "../compiler/compiler.hh"

namespace rexc::utf8::impl {

using detail::View;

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

// The caller has four readable bytes. This common case validates
// three bytes together, leaving the fourth byte untouched.
[[gnu::always_inline]] inline int three(const char* p) {
  uint32_t v;
  __builtin_memcpy(&v, p, sizeof(v));
  if ((v & 0xc0c0f0u) != 0x8080e0u) return -1;
  unsigned cp = ((v & 15) << 12) | ((v >> 2) & 0xfc0) | ((v >> 16) & 63);
  return cp < 2048 || cp - 0xd800 < 0x800 ? -1 : int(cp);
}

// Read a valid scalar or advance one byte on malformed input. Bulk
// matching needs the next possible start even when a sequence is truncated.
[[gnu::always_inline]] inline int read(View s, size_t& pos) {
  auto lead = static_cast<unsigned char>(s[pos]);
  if (lead < 128) {
    ++pos;
    return lead;
  }
  if (s.size() - pos >= 4) {
    auto ptr = reinterpret_cast<const unsigned char*>(s.data() + pos);
    unsigned a = ptr[1], b = ptr[2], c = ptr[3];
    if (lead < 224) {
      if (lead >= 194 && (a & 192) == 128) {
        pos += 2;
        return ((lead & 31) << 6) | (a & 63);
      }
    } else if (lead < 240) {
      unsigned cp = ((lead & 15) << 12) | ((a & 63) << 6) | (b & 63);
      if (((a ^ 128) | (b ^ 128)) < 64 && cp >= 2048 && cp - 0xd800 >= 0x800) {
        pos += 3;
        return int(cp);
      }
    } else {
      unsigned cp =
          ((lead & 7) << 18) | ((a & 63) << 12) | ((b & 63) << 6) | (c & 63);
      if (lead <= 244 && ((a ^ 128) | (b ^ 128) | (c ^ 128)) < 64 &&
          cp - 0x10000 < 0x100000) {
        pos += 4;
        return int(cp);
      }
    }
    ++pos;
    return -1;
  }
  auto start = pos;
  auto value = scalar(s, pos);
  if (value < 0) pos = start + 1;
  return value;
}

// Decode backwards without reading past the candidate boundary or before
// the caller's search offset. A partial scalar never participates in a run.
struct PreviousScalar {
  size_t start;
  int value;
};

constexpr PreviousScalar previous(View s, size_t end, size_t floor = 0) {
  if (end <= floor || end > s.size()) return {end, -1};
  size_t start = end - 1;
  while (start > floor && end - start < 4 && (s[start] & 0xc0) == 0x80) --start;
  size_t next = start;
  int c = scalar(s.substr(0, end), next);
  if (c < 0 || next != end) return {end, -1};
  return {start, c};
}

constexpr size_t width(int c) {
  return 1 + (c >= 128) + (c >= 2048) + (c >= 65536);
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

// Valid UTF-8 literals are self-synchronizing. A union of nonempty
// literal strings has exactly the same byte spans in both alphabets.
constexpr bool literal_union(View s) {
  size_t pos = 0;
  for (;;) {
    bool wrapped = s.substr(pos).starts_with("(?:");
    if (wrapped) pos += 3;
    auto begin = pos;
    while (pos < s.size()) {
      auto c = static_cast<unsigned char>(s[pos]);
      if (c < 128) {
        if (!detail::ordinary_byte[c]) break;
        ++pos;
      } else if (scalar(s, pos) < 0)
        return false;
    }
    if (pos == begin) return false;
    if (wrapped && (pos == s.size() || s[pos++] != ')')) return false;
    if (pos == s.size()) return true;
    if (s[pos++] != '|') return false;
  }
}

// Only nonempty, capture-free ranges can reuse byte iteration verbatim.
// A small positive interval cannot include overlong encodings, surrogates
// or partial scalars. Leave negation, escapes and set algebra to the parser.
enum class CompilePath { scalar, bytes, lower };

constexpr CompilePath compile_path(View pattern,
                                   size_t literal_limit = View::npos) {
  if (!pattern.starts_with('[')) {
    return pattern.size() <= literal_limit && literal_union(pattern)
               ? CompilePath::bytes
               : CompilePath::scalar;
  }
  if (pattern.ends_with('+')) pattern.remove_suffix(1);
  if (!pattern.ends_with(']') || pattern.size() < 5 || pattern.size() > 11)
    return CompilePath::scalar;
  pattern.remove_suffix(1);
  size_t i = 1;
  int lo = scalar(pattern, i);
  if (lo < 0 || i >= pattern.size() || pattern[i++] != '-' ||
      i >= pattern.size())
    return CompilePath::scalar;
  int hi = scalar(pattern, i);
  if (i != pattern.size() || hi < lo) return CompilePath::scalar;
  if (hi < 128) {
    constexpr View special = R"([]^\-&)";
    return special.find(char(lo)) == View::npos &&
                   special.find(char(hi)) == View::npos
               ? CompilePath::bytes
               : CompilePath::scalar;
  }
  if (lo < 128 || hi - lo > 128) return CompilePath::scalar;
  return CompilePath::lower;
}

inline constexpr size_t expansion_limit = 16384;

struct DynamicBytes {
  base::Vec<char> bytes{};

  constexpr void append(char c, size_t origin) {
    if (bytes.size() >= expansion_limit)
      ::rexc::detail::invalid({origin, "UTF-8 expansion too large"});
    bytes.push_back(c);
  }

  View view() const { return {bytes.data(), bytes.size()}; }
};

template <class Output = DynamicBytes>
struct Lower : Output {
  constexpr explicit Lower(View input) : source(input) {}

  View source;
  size_t pos = 0;
  size_t origin = 0;

  constexpr void put(char c) { this->append(c, origin); }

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
    if (c < 0) ::rexc::detail::invalid({at, "invalid UTF-8 pattern"});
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
      int last = base::min(hi, ends[n]);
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
        if (k < n) count = base::min(count, 64 - ((lo / step) & 63));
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
    if (pos == source.size())
      ::rexc::detail::invalid({origin, "incomplete character class"});
    if (source[pos] != '\\') return read();
    if (pos + 1 < source.size() &&
        static_cast<unsigned char>(source[pos + 1]) >= 128)
      ::rexc::detail::invalid({pos, "unsupported UTF-8 escape"});
    detail::Compiler c{source};
    c.pos = pos;
    detail::Bits set;
    auto value = c.character(set);
    if (value < 0)
      ::rexc::detail::invalid({pos, "set escape inside UTF-8 class"});
    pos = c.pos;
    return value;
  }

  constexpr void bracket() {
    bool negate = pos < source.size() && source[pos] == '^';
    if (negate) ++pos;
    base::Vec<base::Pair<int, int>> ranges;
    while (pos < source.size() && (ranges.empty() || source[pos] != ']')) {
      if (source.substr(pos, 2) == "[:")
        ::rexc::detail::invalid({pos, "unsupported UTF-8 named class"});
      if (pos + 1 < source.size() && source[pos] == '\\' &&
          View("dDsSwW").find(source[pos + 1]) != View::npos) {
        detail::Compiler c{source};
        c.pos = pos;
        detail::Bits bits;
        c.character(bits);
        pos = c.pos;
        if (source.substr(pos, 1) == "-" && source.substr(pos, 2) != "-]")
          ::rexc::detail::invalid({pos, "set as range endpoint"});
        for (int i = 0; i < 128;) {
          if (!bits.has(i)) {
            ++i;
            continue;
          }
          int start = i++;
          while (i < 128 && bits.has(i)) ++i;
          ranges.emplace_back(start, i - 1);
        }
        if (bits.has(128)) ranges.emplace_back(128, 0x10ffff);
        if (ranges.size() > 256)
          ::rexc::detail::invalid({origin, "too many UTF-8 ranges"});
        continue;
      }
      int a = character(), b = a;
      if (pos + 1 < source.size() && source[pos] == '-' &&
          source[pos + 1] != ']') {
        ++pos;
        b = character();
        if (b < a) ::rexc::detail::invalid({pos, "invalid range"});
      }
      if (ranges.size() == 256)
        ::rexc::detail::invalid({origin, "too many UTF-8 ranges"});
      ranges.emplace_back(a, b);
    }
    if (pos == source.size())
      ::rexc::detail::invalid({origin, "unclosed UTF-8 class"});
    ++pos;
    base::sort(ranges.begin(), ranges.end());
    int cursor = 0;
    for (auto [a, b] : ranges) {
      if (negate)
        range(cursor, a - 1);
      else
        range(base::max(cursor, a), b);
      cursor = base::max(cursor, b + 1);
    }
    if (negate) range(cursor, 0x10ffff);
    if (first) emit(R"([^\x00-\xff])");
  }

  constexpr void build() {
    bool dot_all = false;
    base::Vec<unsigned char> scopes;
    while (pos < source.size()) {
      origin = pos;
      unsigned char c = source[pos];
      if (c == '(') {
        if (source.substr(pos, 2) == "(?" && pos + 2 < source.size() &&
            View("ismx").find(source[pos + 2]) != View::npos) {
          auto end = source.find_first_not_of("sm", pos + 2);
          if (end == View::npos || (source[end] != ':' && source[end] != ')'))
            ::rexc::detail::invalid({pos, "use Unicode mode for inline flags"});
          if (source[end] == ':') scopes.push_back(dot_all);
          dot_all |= source.substr(pos, end - pos).find('s') != View::npos;
          emit(source.substr(pos, end + 1 - pos));
          pos = end + 1;
          continue;
        }
        scopes.push_back(dot_all);
      } else if (c == ')' && !scopes.empty()) {
        dot_all = scopes.back();
        scopes.pop_back();
      }
      if (c == '\\') {
        ++pos;
        if (pos == source.size())
          ::rexc::detail::invalid({origin, "trailing escape"});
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
            ::rexc::detail::invalid({origin, "unsupported UTF-8 escape"});
          put('\\');
          put(e);
        }
      } else if (c == '.' || c == '[' || c >= 128) {
        emit("(?:");
        first = true;
        if (c == '.') {
          ++pos;
          if (dot_all)
            range(0, 0x10ffff);
          else {
            range(0, 9);
            range(11, 0x10ffff);
          }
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

}  // namespace rexc::utf8::impl

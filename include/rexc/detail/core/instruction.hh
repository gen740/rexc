#pragma once
#include <stddef.h>
#include <stdint.h>

namespace rexc::detail {

using ::size_t;

enum class Mode { full, prefix, search };

constexpr int limit = 256;
constexpr size_t static_program_limit = 2048;
constexpr size_t program_limit = 16384;

// Keep shared lookup tables on whole 64- and 128-byte cache lines even
// when unrelated constants precede them. Align storage, not plan types.
constexpr size_t table_alignment = 128;

constexpr bool valid_tag(int tag, size_t groups) {
  return tag >= 2 && size_t(tag) / 2 < groups;
}

constexpr size_t compact_names = 33;
constexpr size_t max_names = 257;

struct ByteSet {
  uint64_t words[4]{};

  constexpr bool has(int c) const { return words[c / 64] >> (c % 64) & 1; }

  constexpr void set(int c) { words[c / 64] |= uint64_t{1} << (c % 64); }

  constexpr void range(int lo, int hi) {
    if (lo > hi) return;
    constexpr auto all = ~uint64_t{0};
    const auto first = lo / 64, last = hi / 64;
    const auto from = all << (lo % 64), to = all >> (63 - hi % 64);
    if (first == last) {
      words[first] |= from & to;
      return;
    }
    words[first] |= from;
    for (int i = first + 1; i < last; ++i) words[i] = all;
    words[last] |= to;
  }

  constexpr void invert() {
    for (auto& w : words) w = ~w;
  }

  constexpr bool operator==(const ByteSet&) const = default;
};

struct Name {
  size_t offset = 0, length = 0;
};
enum class Op {
  empty,
  seq,
  literal,
  alt,
  repeat,
  group,
  byte,
  begin,
  end,
  save,
  accept,
  boundary,
  lazy,
  lazy_repeat
};

struct Node {
  Op op;
  int a = 0, b = 0, c = 0;
};

constexpr bool digit(int c) { return c >= '0' && c <= '9'; }

constexpr bool letter(int c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

constexpr bool word(int c) { return digit(c) || letter(c); }

// The last byte of the C++ literal is a terminator, not a metacharacter.
alignas(table_alignment) inline constexpr auto ordinary_byte = [] {
  struct Table {
    bool bytes[256];
    constexpr const bool* data() const { return bytes; }
    constexpr bool operator[](unsigned char c) const { return bytes[c]; }
  } table{};
  for (bool& b : table.bytes) b = true;
  constexpr char special[] = R"(\.[]()|^$*+?{})";
  for (size_t i = 0; i + 1 < sizeof(special); ++i)
    table.bytes[static_cast<unsigned char>(special[i])] = false;
  return table;
}();

}  // namespace rexc::detail

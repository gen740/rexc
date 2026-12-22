#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string_view>
#include <vector>

namespace rexc {

struct Error {
  std::size_t offset;
  std::string_view detail;
};

namespace detail {

using std::size_t;
using View = std::string_view;
constexpr int limit = 256;
// One whole-match slot and eight inline captures, each with two boundaries.
constexpr size_t inline_slots = 1 + 8;
constexpr size_t inline_tags = 2 * inline_slots;
constexpr size_t program_limit = 16384;

// Keep shared lookup tables on whole 64- and 128-byte cache lines even
// when unrelated constants precede them. Align storage, not plan types.
constexpr size_t table_alignment = 128;

constexpr bool valid_tag(int tag, size_t groups) {
  return tag >= 2 && size_t(tag) / 2 < groups;
}

struct Bits {
  std::uint64_t words[4]{};

  constexpr bool has(int c) const { return words[c / 64] >> (c % 64) & 1; }

  constexpr void set(int c) { words[c / 64] |= std::uint64_t{1} << (c % 64); }

  constexpr void range(int lo, int hi) {
    if (lo > hi) return;
    constexpr auto all = ~std::uint64_t{0};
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

  // Visit set bits in order, including when the indices represent NFA PCs.
  constexpr void for_each(auto fn) const {
    for (int i = 0; i < 4; ++i)
      for (auto w = words[i]; w; w &= w - 1) fn(i * 64 + std::countr_zero(w));
  }

  // Each byte selects eight consecutive membership flags.
  alignas(table_alignment) static constexpr auto unpack = [] {
    std::array<std::array<unsigned char, 8>, 256> rows{};
    for (unsigned i = 0; i < rows.size(); ++i)
      for (unsigned j = 0; j < 8; ++j) rows[i][j] = (i >> j) & 1;
    return rows;
  }();

  constexpr void expand(unsigned char* table) const {
    for (int i = 0; i < 4; ++i) {
      auto bits = words[i];
      for (int j = 0; j < 64; j += 8) {
        auto& row = unpack[(bits >> j) & 255];
        std::copy_n(row.data(), 8, table + 64 * i + j);
      }
    }
  }

  constexpr bool operator==(const Bits&) const = default;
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

struct Row {
  bool accept = false;
};

// Group zero always names the whole input. The parser checks the bound
// before appending both in the direct and general paths.
struct Names {
  static constexpr size_t compact = 33;
  static constexpr size_t capacity = 257;
  std::array<Name, compact> entries{};
  std::vector<Name> extra{};
  // Slot zero is implicit. Keep the public capture count directly so
  // group walks have a bounded, unsigned limit without a subtraction.
  static_assert(capacity - 1 <= UINT16_MAX);
  std::uint16_t captured = 0;

  constexpr size_t size() const { return size_t(captured) + 1; }

  constexpr std::uint16_t captures() const { return captured; }

  constexpr const Name* begin() const { return entries.data(); }

  constexpr Name& operator[](size_t i) {
    return i < compact ? entries[i] : extra[i - compact];
  }

  constexpr Name operator[](size_t i) const {
    return i < compact ? entries[i] : extra[i - compact];
  }

  constexpr void push_back(Name name) {
    const size_t count = size();
    if (count >= capacity) throw Error{0, "capture limit exceeded"};
    if (count < compact)
      entries[count] = name;
    else
      extra.push_back(name);
    ++captured;
  }
};

struct Program {
  Names names;
  std::vector<Bits> sets;
  std::vector<Node> code;
  int entry = 0;
  bool straight = true;
  int run_set = -1;
  size_t min_bytes = 0;
  size_t minimum = 0;
  size_t length = 0;
  std::array<unsigned char, 256> classes{};
  int width = 0;
  std::vector<Row> rows;
  std::vector<std::uint16_t> edges;
};

constexpr bool digit(int c) { return c >= '0' && c <= '9'; }

constexpr bool letter(int c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

constexpr bool word(int c) { return digit(c) || letter(c); }

alignas(table_alignment) inline constexpr auto word_table = [] {
  std::array<bool, 256> result{};
  for (int c = 0; c < 256; ++c) result[c] = word(c);
  return result;
}();

// Unescaped bytes outside classes have the same spelling in both front ends.
alignas(table_alignment) inline constexpr auto ordinary_byte = [] {
  std::array<bool, 256> result{};
  result.fill(true);
  for (unsigned char c : View(R"(\.[]()|^$*+?{})")) result[c] = false;
  return result;
}();

inline constexpr Bits word_bytes = [] {
  Bits mask;
  for (int i = 0; i < 128; ++i)
    if (word(i)) mask.set(i);
  return mask;
}();

// A change in any predicate starts a new interval. Include word
// membership when an assertion can distinguish adjacent input bytes.
constexpr Bits byte_cuts(const auto& sets, bool boundary) {
  Bits cuts;
  cuts.set(0);
  auto add = [&](const Bits& set) {
    std::uint64_t carry = 0;
    for (int i = 0; i < 4; ++i) {
      auto w = set.words[i];
      cuts.words[i] |= w ^ ((w << 1) | carry);
      carry = w >> 63;
    }
  };
  for (const auto& set : sets) add(set);
  if (boundary) add(word_bytes);
  return cuts;
}

// Refine one representative per interval. Disjoint intervals can share
// a column if every predicate and word assertion agrees. A lazy table
// can keep distinct columns when the uncompressed row is already small.
constexpr int partition_bytes(auto& classes, const auto& sets, int alphabet,
                              bool boundary, int capacity, int keep = 0) {
  auto cuts = byte_cuts(sets, boundary);
  unsigned char starts[256];
  int ranges = 0;
  for (int w = 0; w * 64 < alphabet; ++w)
    for (auto mask = cuts.words[w]; mask; mask &= mask - 1) {
      int c = w * 64 + std::countr_zero(mask);
      if (c >= alphabet) break;
      starts[ranges++] = static_cast<unsigned char>(c);
    }
  unsigned char columns[256];
  int count = ranges;
  const bool refine = ranges > keep || ranges > capacity;
  if (refine) {
    count = 1 + int(boundary);
    for (int i = 0; i < ranges; ++i) columns[i] = boundary && word(starts[i]);
    for (const auto& set : sets) {
      int ids[512];
      std::fill_n(ids, 2 * count, 0);
      count = 0;
      for (int i = 0; i < ranges; ++i) {
        auto& id = ids[2 * columns[i] + set.has(starts[i])];
        if (!id) id = ++count;
        columns[i] = static_cast<unsigned char>(id - 1);
      }
      if (count > capacity) return 0;
    }
  }
  if (count > capacity) return 0;
  for (int i = 0; i < ranges; ++i) {
    int end = i + 1 < ranges ? starts[i + 1] : alphabet;
    std::fill_n(&classes[starts[i]], end - starts[i],
                static_cast<unsigned char>(refine ? columns[i] : i));
  }
  return count;
}

}  // namespace detail
}  // namespace rexc

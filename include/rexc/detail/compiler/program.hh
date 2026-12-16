#pragma once
#include <array>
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
constexpr size_t inline_tags = 18;
constexpr size_t program_limit = 16384;

constexpr bool valid_tag(int tag, size_t groups) {
  return tag >= 2 && size_t(tag) / 2 < groups;
}

struct Bits {
  std::uint64_t words[4]{};

  constexpr bool has(int c) const { return words[c / 64] >> (c % 64) & 1; }

  constexpr void set(int c) { words[c / 64] |= std::uint64_t{1} << (c % 64); }

  constexpr void range(int lo, int hi) {
    for (int i = lo; i <= hi; ++i) set(i);
  }

  constexpr void invert() {
    for (auto& w : words) w = ~w;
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

// Refine the byte partition with each predicate. Two distinct ranges
// share a column when every instruction and word boundary agrees.
constexpr int partition_bytes(auto& classes, const auto& sets, int alphabet,
                              bool boundary, int capacity) {
  for (int i = 0; i < alphabet; ++i) classes[i] = boundary && word(i);
  int count = 1 + int(boundary);
  for (auto& set : sets) {
    int ids[512]{};
    count = 0;
    for (int i = 0; i < alphabet; ++i) {
      auto& id = ids[2 * classes[i] + set.has(i)];
      if (!id) id = ++count;
      classes[i] = static_cast<unsigned char>(id - 1);
    }
    if (count > capacity) return 0;
  }
  return count;
}

}  // namespace detail
}  // namespace rexc

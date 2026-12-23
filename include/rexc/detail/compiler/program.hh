#pragma once
#include "../base/storage.hh"
#include "../core/capture.hh"
#include "../core/instruction.hh"

namespace rexc {

struct Error {
  size_t offset;
  rexc::View detail;
};

namespace detail {

// Only internal invariants and invalid constant expressions reach here.
// Runtime pattern errors are propagated through CompileResult.
[[noreturn]] inline void invalid(Error error) {
#if defined(__cpp_exceptions)
  throw error;
#else
  (void)error;
  __builtin_trap();
#endif
}

using rexc::View;

// One whole-match slot and eight inline captures, each with two boundaries.
constexpr size_t inline_slots = 1 + 8;
constexpr size_t inline_tags = 2 * inline_slots;

struct Bits : ByteSet {
  // Visit set bits in order, including when the indices represent NFA PCs.
  constexpr void for_each(auto fn) const {
    for (int i = 0; i < 4; ++i)
      for (auto w = words[i]; w; w &= w - 1) fn(i * 64 + base::countr_zero(w));
  }

  // Each byte selects eight consecutive membership flags.
  alignas(table_alignment) static constexpr auto unpack = [] {
    base::Array<base::Array<unsigned char, 8>, 256> rows{};
    for (unsigned i = 0; i < rows.size(); ++i)
      for (unsigned j = 0; j < 8; ++j) rows[i][j] = (i >> j) & 1;
    return rows;
  }();

  constexpr void expand(unsigned char* table) const {
    for (int i = 0; i < 4; ++i) {
      auto bits = words[i];
      for (int j = 0; j < 64; j += 8) {
        auto& row = unpack[(bits >> j) & 255];
        base::copy_n(row.data(), 8, table + 64 * i + j);
      }
    }
  }

  // Pack up to eight independent membership bits per byte. Each unpacked
  // lane is 0 or 1, so the shifts never carry into the next byte.
  static void expand_flags(unsigned char* table, const auto&... sets) {
    static_assert(sizeof...(sets) > 0 && sizeof...(sets) <= 8);
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 64; j += 8) {
        uint64_t flags = 0;
        unsigned bit = 0;
        ((flags |= base::bit_cast<uint64_t>(unpack[(sets.words[i] >> j) & 255])
                   << bit++),
         ...);
        __builtin_memcpy(table + 64 * i + j, &flags, sizeof(flags));
      }
  }

  constexpr bool operator==(const Bits&) const = default;
};

struct Row {
  bool accept = false;
};

// Counting captures and retaining names have different storage needs.
// Group zero is implicit. Only a named group can grow the overflow table.
struct Names {
  static constexpr size_t compact = compact_names;
  static constexpr size_t capacity = max_names;
  static constexpr size_t local = 3;
  base::Array<Name, local> entries{};
  base::Vec<Name> extra{};
  static_assert(capacity - 1 <= UINT16_MAX);
  uint16_t captured = 0;

  constexpr size_t size() const { return size_t(captured) + 1; }

  constexpr uint16_t captures() const { return captured; }

  constexpr Name operator[](size_t i) const {
    if (!i) return {};
    if (i <= local) return entries[i - 1];
    return i - local <= extra.size() ? extra[i - local - 1] : Name{};
  }

  constexpr void push_back(Name name) {
    if (size() >= capacity)
      ::rexc::detail::invalid({0, "capture limit exceeded"});
    ++captured;
    if (!name.length) return;
    if (captured <= local) {
      entries[captured - 1] = name;
    } else {
      extra.resize(captured - local);
      extra.back() = name;
    }
  }

  // Rebase the parser's offsets into owned text before the pattern expires.
  void retain(View pattern, base::Text& text) {
    auto save = [&](Name& name) {
      if (!name.length) return;
      auto offset = text.size();
      text.append(pattern.substr(name.offset, name.length));
      name.offset = offset;
    };
    for (size_t i = 0; i < captured && i < local; ++i) save(entries[i]);
    for (auto& name : extra) save(name);
  }
};

// Only determinized programs and lazy walkers with a byte partition need a
// column map. It is always exactly one byte per input symbol. A compiler
// rebuilding a full verifier owns its copy, never the published map.
class ByteColumns {
  using Table = base::Array<unsigned char, 256>;
  Table* table = nullptr;

 public:
  constexpr ByteColumns() = default;

  constexpr ByteColumns(const ByteColumns& src) {
    if (src.table) write() = *src.table;
  }

  constexpr ByteColumns(ByteColumns&& src) noexcept
      : table(base::exchange(src.table, nullptr)) {}

  constexpr ByteColumns& operator=(ByteColumns src) noexcept {
    base::swap(table, src.table);
    return *this;
  }

  constexpr ~ByteColumns() {
    if (__builtin_is_constant_evaluated())
      delete table;
    else
      base::deallocate(table);
  }

  constexpr Table& write() {
    if (!table) {
      if (__builtin_is_constant_evaluated())
        table = new Table{};
      else
        table = base::construct(base::allocate<Table>(1));
    }
    return *table;
  }

  constexpr unsigned char operator[](size_t i) const {
    REXC_DETAIL_ASSERT(table);
    return (*table)[i];
  }

  constexpr unsigned char& operator[](size_t i) { return write()[i]; }

  constexpr operator Table() const { return table ? *table : Table{}; }

  constexpr bool operator==(const ByteColumns& rhs) const {
    return table && rhs.table ? *table == *rhs.table : table == rhs.table;
  }
};

struct Program {
  // Entry checks need only the bounds and the leading predicate.
  size_t min_bytes = 0, length = 0, minimum = 0;
  int entry = 0, width = 0, run_set = -1;
  bool straight = true;
  base::Vec<Bits> sets;
  base::Vec<Node> code;
  Names names;
  ByteColumns classes;
  base::Vec<Row> rows;
  base::Vec<uint16_t> edges;
};

alignas(table_alignment) inline constexpr auto word_table = [] {
  base::Array<bool, 256> result{};
  for (int c = 0; c < 256; ++c) result[c] = word(c);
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
    uint64_t carry = 0;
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
      int c = w * 64 + base::countr_zero(mask);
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
      base::fill_n(ids, 2 * count, 0);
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
    base::fill_n(&classes[starts[i]], end - starts[i],
                 static_cast<unsigned char>(refine ? columns[i] : i));
  }
  return count;
}

}  // namespace detail

}  // namespace rexc

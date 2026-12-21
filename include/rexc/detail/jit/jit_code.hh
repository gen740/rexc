#pragma once
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>

#include "../compiler/program.hh"

namespace rexc::detail {

// Unsigned differences avoid narrowing either endpoint before checking
// signed branch reach. The caller supplies instruction or byte units.
template <unsigned Bits>
constexpr bool displacement(size_t from, size_t to, std::uint32_t& out) {
  static_assert(Bits > 1 && Bits <= 32);
  constexpr auto reach = size_t{1} << (Bits - 1);
  if (to >= from ? to - from >= reach : from - to > reach) return false;
  out = static_cast<std::uint32_t>(to - from);
  if constexpr (Bits < 32) out &= (std::uint32_t{1} << Bits) - 1;
  return true;
}

// Both emitters require a contiguous partition, complete rows and only
// state destinations. Return labels are reserved for the emitter itself.
inline bool native_rows(const Program& p, unsigned (&ends)[256]) {
  auto states = p.rows.size();
  if (!states || states > 512 || p.width < 1 || p.width > 256 ||
      p.edges.size() != states * p.width || p.classes[0] != 0)
    return false;
  unsigned group = 0;
  for (unsigned c = 1; c < 256; ++c) {
    if (p.classes[c] == group) continue;
    if (p.classes[c] != group + 1) return false;
    ends[group++] = c - 1;
  }
  if (group + 1 != unsigned(p.width)) return false;
  ends[group] = 255;
  for (auto dst : p.edges)
    if (dst >= states) return false;
  return true;
}

// The intervals in a native row are sorted by byte. Start at the
// nearer end of a self-loop to reduce comparisons on repeated visits.
// Either order tests the same boundaries and shares adjacent targets.
template <class Compare>
unsigned native_transitions(const std::uint16_t* row, int width, unsigned state,
                            const unsigned* ends, Compare compare) {
  int last = width - 1;
  bool reverse = false;
  for (int i = 0; i < width / 2; ++i) {
    if (row[i] == state) break;
    if (row[last - i] == state) {
      reverse = true;
      break;
    }
  }
  if (reverse) {
    for (int j = last; j > 0; --j)
      if (row[j] != row[j - 1]) compare(ends[j - 1], true, row[j]);
    return row[0];
  }
  for (int j = 0; j < last; ++j)
    if (row[j] != row[j + 1]) compare(ends[j], false, row[j]);
  return row[last];
}

// A fixed-width path needs one length guard, not a DFA row per byte.
// Keep the class data in the executable image so the generated function
// never holds a pointer to the temporary program.
template <class Writer>
size_t emit_predicates(Writer& w, const Program& p) {
  if (!p.length || p.length > 127 || p.code.empty() ||
      size_t(p.entry) + 1 != p.code.size() || p.sets.size() > limit)
    return 0;

  struct Ref {
    std::uint16_t location, id;
  };

  Ref refs[127];
  unsigned table = 0, offset = 0;
  w.check_length(p.length);
  for (int pc = p.entry; pc > 0; --pc) {
    auto n = p.code[pc];
    if (n.b != pc - 1) return 0;
    if (n.op == Op::save || (n.op == Op::begin && pc == p.entry && !n.a))
      continue;
    if (n.op != Op::byte || offset >= p.length || unsigned(n.a) >= p.sets.size())
      return 0;
    auto at = w.predicate(offset++, p.sets[n.a]);
    if (at) refs[table++] = {at, static_cast<std::uint16_t>(n.a)};
  }
  if (offset != p.length) return 0;
  size_t bytes = w.finish(0);
  if (!bytes || !table) return bytes;
  auto start = (bytes + 7) & ~size_t(7);
  auto size = p.sets.size() * sizeof(Bits);
  if (start + size > Writer::byte_capacity) return 0;
  auto dst = reinterpret_cast<unsigned char*>(w.dst);
  std::memset(dst + bytes, 0, start - bytes);
  std::memcpy(dst + start, p.sets.data(), size);
  for (unsigned i = 0; i < table; ++i)
    w.bind_table(refs[i].location, start + sizeof(Bits) * refs[i].id);
  return start + size;
}

struct KernelCode {
  enum Condition { equal, different, exhausted, below };

  static constexpr size_t max_bytes = 16384;
  static constexpr size_t inline_bytes = 2048;

  KernelCode() = default;
  KernelCode(const KernelCode&) = delete;
  KernelCode& operator=(const KernelCode&) = delete;

  size_t size() const { return used; }

  const unsigned char* data() const { return bytes; }

  unsigned char* data() { return bytes; }

  size_t furthest = 0;
  bool failed = false;

  bool patchable(size_t at, size_t target) {
    if (failed || at > size() || size() - at < 4 || target > size())
      return false;
    if (target > furthest) furthest = target;
    return true;
  }

  void emit(std::initializer_list<unsigned char> x) {
    append(x.begin(), x.size());
  }

  void words(std::initializer_list<std::uint32_t> values) {
    // Both native targets use little-endian words.
    append(values.begin(), values.size() * sizeof(std::uint32_t));
  }

  void word(std::uint32_t v) { words({v}); }

 protected:
  bool append(const void* src, size_t n) {
    if (failed || n > max_bytes - used) {
      failed = true;
      return false;
    }
    if (!n) return true;
    if (used + n > capacity) grow();
    std::memcpy(bytes + used, src, n);
    used += n;
    return true;
  }

 private:
  // Assembly is temporary. Small kernels stay on the stack. Larger ones
  // grow once, preserving the byte offsets of all pending branches.
  unsigned char local[inline_bytes];
  std::unique_ptr<unsigned char[]> spill;
  unsigned char* bytes = local;
  size_t used = 0, capacity = inline_bytes;

  [[gnu::noinline]] void grow() {
    spill = std::make_unique_for_overwrite<unsigned char[]>(max_bytes);
    std::memcpy(spill.get(), local, used);
    bytes = spill.get();
    capacity = max_bytes;
  }
};

}  // namespace rexc::detail

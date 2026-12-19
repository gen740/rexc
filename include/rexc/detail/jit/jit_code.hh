#pragma once
#include <cstring>
#include <initializer_list>
#include <iterator>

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
  std::vector<unsigned char> code;
  size_t furthest = 0;
  bool failed = false;

  bool patchable(size_t at, size_t target) {
    if (failed || at > code.size() || code.size() - at < 4 ||
        target > code.size())
      return false;
    if (target > furthest) furthest = target;
    return true;
  }

  void emit(std::initializer_list<unsigned char> x) {
    if (failed || code.size() > max_bytes ||
        x.size() > max_bytes - code.size()) {
      failed = true;
      return;
    }
    code.insert(code.end(), x);
  }

  void word(std::uint32_t v) {
    if (failed || code.size() > max_bytes - 4) {
      failed = true;
      return;
    }
    for (int i = 0; i < 4; ++i) code.push_back((v >> (8 * i)) & 255);
  }
};

}  // namespace rexc::detail

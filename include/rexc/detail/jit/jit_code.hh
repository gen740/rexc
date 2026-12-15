#pragma once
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

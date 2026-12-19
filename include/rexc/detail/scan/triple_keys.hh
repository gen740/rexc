#pragma once
#include "scan.hh"

namespace rexc::detail {

// Two alternatives with a fixed three-byte constraint at the same
// displacement. Preserve source order by returning the earliest lane
// and leaving the actual branch decision to the original verifier.
struct TripleKeys {
  unsigned char key[2][3]{};
  bool ready = false;

  // Folding is a necessary condition only. The verifier checks the full class.
  constexpr bool add(const auto& p, int pc, int arm, size_t offset = 0,
                     bool fold = false) {
    for (size_t j = 0; j < offset + 3;) {
      auto n = p.code[pc];
      pc = n.b;
      if (n.op == Op::save) continue;
      if (n.op != Op::byte) return false;
      if (j >= offset) {
        if (fold) {
          int c = folded_key(p.sets[n.a]);
          if (c < 0) return false;
          key[arm][j - offset] = c;
        } else {
          Interval r(p.sets[n.a]);
          if (r.lo != r.hi) return false;
          key[arm][j - offset] = r.lo;
        }
      }
      ++j;
    }
    return true;
  }

  template <bool Fold = false>
  size_t next(View s, size_t pos) const {
    constexpr unsigned char fold = Fold ? 32 : 0;
    if (pos >= s.size()) return View::npos;
    auto at = scan_two_keys<2, true, Fold>(
        s, pos, [&](int i, int j) { return key[i][j]; });
    if (at != View::npos) return at;
    for (; s.size() - pos >= 3; ++pos)
      for (auto& k : key)
        if ((static_cast<unsigned char>(s[pos]) | fold) == k[0] &&
            (static_cast<unsigned char>(s[pos + 1]) | fold) == k[1] &&
            (static_cast<unsigned char>(s[pos + 2]) | fold) == k[2])
          return pos;
    return View::npos;
  }
};

}  // namespace rexc::detail

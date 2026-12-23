#pragma once
#include "../base/util.hh"
#include "../scan/edge_scan.hh"
#include "../scan/word_runs.hh"
#include "chain.hh"

namespace rexc::detail {

// A word between two boundaries can satisfy at most one distinct
// length. For ties retain the first branch in source order.
struct WordChoices {
  unsigned char group[limit]{};
  size_t minimum = limit;

  // Only start at a word boundary or immediately after a complete hit.
  Capture next(View text, size_t start, size_t& index) const {
    Capture hit;
    WordRuns::each(text.substr(start), minimum, [&](size_t at, size_t len) {
      if (len >= limit || !group[len]) return false;
      index = group[len];
      hit = text.substr(start + at, len);
      return true;
    });
    return hit;
  }

  bool collect(const Program& p, int pc) {
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(p, n.a) && collect(p, n.b);
    if (n.op != Op::save || n.a % 2 || !valid_tag(n.a, p.names.size()))
      return false;
    size_t width = 0;
    auto t = p.code[n.b];
    while (t.op == Op::byte) {
      if (p.sets[t.a] != word_bytes) return false;
      ++width;
      t = p.code[t.b];
    }
    if (!width || width >= limit || t.op != Op::save || t.a != n.a + 1)
      return false;
    auto tail = p.code[t.b];
    if (tail.op != Op::boundary || tail.a || tail.b) return false;
    if (!group[width]) group[width] = n.a / 2;
    minimum = base::min(minimum, width);
    return true;
  }
};

}  // namespace rexc::detail

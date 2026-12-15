#pragma once
#include "../engine/run.hh"
#include "scan_alternatives.hh"
#include "../engine/sequence.hh"

namespace rexc::detail {

// For C{m,n}(literal|...) look for a literal first. Recover the leftmost
// start by walking back at most n bytes, then check longer eligible prefixes
// in greedy order. This last step matters when two literals overlap.
struct ChoiceWindow {
  Alternatives words;
  Bits lead;
  size_t minimum = 0, maximum = 0;

  constexpr bool build(const auto& p) {
    if (p.names.size() != 2 || p.code.size() > limit) return false;
    int pc = p.entry;
    int id = -1;
    while (p.code[pc].op == Op::byte) {
      auto t = p.code[pc];
      if (id >= 0 && t.a != id) return false;
      id = t.a;
      ++minimum;
      pc = t.b;
    }
    maximum = minimum;
    while (p.code[pc].op == Op::alt) {
      auto t = p.code[pc], child = p.code[t.a];
      if (child.op != Op::byte || child.b != t.b || (id >= 0 && child.a != id))
        return false;
      id = child.a;
      ++maximum;
      pc = t.b;
    }
    if (!maximum || maximum > 32 || p.code[pc].op != Op::save ||
        p.code[pc].a != 2)
      return false;
    lead = p.sets[id];
    // Stop at the closing tag instead of copying the entire program.
    words.build(p, p.code[pc].b, true);
    // No optional or repeated tail is admitted into this fixed window.
    if (!words.count || words.extended) return false;
    return true;
  }

  void search(View text, size_t start, Capture* out) const {
    if (start > text.size() || text.size() - start < minimum) return;
    for (size_t pos = start + minimum; pos < text.size(); ++pos) {
      auto hit = words.search(text, pos);
      if (hit.empty()) return;
      pos = hit.data() - text.data();
      size_t first = pos;
      while (first > start && pos - first < maximum &&
             lead.has((unsigned char)text[first - 1]))
        --first;
      if (pos - first < minimum) continue;
      size_t last = pos;
      while (last < text.size() && last - first < maximum &&
             lead.has((unsigned char)text[last]))
        ++last;
      for (; last > pos; --last) {
        auto later = words.verify_all(text.substr(last));
        if (!later.empty()) {
          hit = later;
          break;
        }
      }
      out[1] = hit;
      out[0] = text.substr(first, last - first + hit.size());
      return;
    }
  }
};

}  // namespace rexc::detail

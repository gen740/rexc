#pragma once
#include <string>

#include "static_search.hh"

// The pipeline is one translation unit, with all 15 expressions.
size_t search(View input) {
  std::string seq(input);
  auto replace = [&](auto scan, View to) {
    std::string next;
    next.reserve(seq.size());
    size_t pos = 0;
    scan(seq, [&](View m, size_t) {
      size_t at = m.data() - seq.data();
      next.append(seq, pos, at - pos);
      next.append(to);
      pos = at + m.size();
      return false;
    });
    next.append(seq, pos);
    seq.swap(next);
  };
#define SCAN(pat) [](View s, auto f) { each<pat, false>(s, f); }
  if (seq.size() != 1016745) return 0;
  replace(SCAN(R"(>[^\n]*\n|\n)"), "");
  if (seq.size() != 1000000) return 0;
  auto count = [&](auto scan) {
    size_t n = 0;
    scan(seq, [&](View, size_t) {
      ++n;
      return false;
    });
    return n;
  };
  if (count(SCAN("agggtaaa|tttaccct")) != 6 ||
      count(SCAN("[cgt]gggtaaa|tttaccc[acg]")) != 26 ||
      count(SCAN("a[act]ggtaaa|tttacc[agt]t")) != 86 ||
      count(SCAN("ag[act]gtaaa|tttac[agt]ct")) != 58 ||
      count(SCAN("agg[act]taaa|ttta[agt]cct")) != 113 ||
      count(SCAN("aggg[acg]aaa|ttt[cgt]ccct")) != 31 ||
      count(SCAN("agggt[cgt]aa|tt[acg]accct")) != 31 ||
      count(SCAN("agggta[cgt]a|t[acg]taccct")) != 32 ||
      count(SCAN("agggtaa[cgt]|[acg]ttaccct")) != 43)
    return 0;
  replace(SCAN("tHa[Nt]"), "<4>");
  replace(SCAN("aND|caN|Ha[DS]|WaS"), "<3>");
  replace(SCAN("a[NSt]|BY"), "<2>");
  replace(SCAN("<[^>]*>"), "|");
  replace(SCAN(R"(\|[^|][^|]*\|)"), "-");
#undef SCAN
  return seq.size();
}

#include <iostream>
#include <random>
#include <rexc/rexc.hh>
#include <string>
#include <vector>

// Use the unfiltered Thompson runner as an oracle for the optimized public
// operations. Compare addresses as well as contents to catch shifted spans.
int main() {
  using namespace rexc::detail;
  std::mt19937 rng(242);
  std::string atoms[]{"a", "b",   "[ab]", "[bc]",    "[^a]",
                      "c", "(a)", "(b+)", "(?:a|b)", "(c){0}"};
  std::string quant[]{"", "?", "+", "*", "{1,2}", "{0,2}"};
  unsigned n = 0;
  for (int k = 0; k < 1500; k++) {
    std::string pat;
    for (int j = rng() % 5 + 1; j > 0; --j) {
      auto atom = atoms[rng() % 10];
      pat += atom;
      if (atom != "(c){0}") pat += quant[rng() % 6];
    }
    auto native = rexc::compile(pat);
    auto re = rexc::compile(pat, rexc::Backend::portable);
    if (!re || !native) {
      std::cerr << "Failed to compile generated pattern " << pat << '\n';
      return 1;
    }
    auto p = Compiler{pat}.build();
    LargePlan wide(p);
    std::vector<size_t> workspace;
    std::vector<size_t> scratch(4 * p.code.size() * p.names.size());
    for (int i = 0; i < 50; i++) {
      std::string s;
      for (int j = rng() % 30; j > 0; --j) s += "abcc "[rng() % 5];
      for (auto mode : {Mode::search, Mode::prefix, Mode::full}) {
        size_t start = mode == Mode::search ? rng() % (s.size() + 1) : 0;
        Capture out[33]{};
        execute(p, s, mode, start, scratch.data(), out);
        auto got = mode == Mode::full     ? re->match(s)
                   : mode == Mode::prefix ? re->prefix(s)
                                          : re->search_from(s, start);
        auto jit = mode == Mode::full     ? native->match(s)
                   : mode == Mode::prefix ? native->prefix(s)
                                          : native->search_from(s, start);
        Capture large[33]{};
        wide.run(p, s, mode, start, large, workspace);
        n += 3;
        for (size_t g = 0; g < p.names.size(); g++)
          if (large[g] != out[g] || got[g] != out[g] || jit[g] != out[g] ||
              (out[g] && (out[g]->data() != large[g]->data() ||
                          out[g]->data() != got[g]->data() ||
                          out[g]->data() != jit[g]->data()))) {
            std::cerr << pat << " input '" << s << "' start " << start
                      << " mode " << int(mode) << " group " << g << '\n';
            return 1;
          }
      }
    }
  }
  // Reuse each native cache across different class sequences, starting
  // offsets and partial cycles. Include fresh starts and older survivors.
  for (auto pattern :
       {"(?:[a-z]+!|[0-9]+#)", "(?:[ab]+c|a+b*d)", "(?:[ab]c)+!",
        "(?:[a-z]bc|[0-9]x)+!", "(?:[ab]cde|[cd]b)+!", "[ab]*a[ab]{6}!"}) {
    auto p = Compiler{pattern}.build();
    auto native = rexc::compile(pattern);
    if (!native) return 1;
    std::vector<size_t> scratch(4 * p.code.size());
    for (std::string unit : {"a", "ab", "ac", "abc", "acde", "cb", "3x", "12"}) {
      std::string text(23, '?');
      while (text.size() < 1200) text += unit;
      for (int j = 0; j < 12; ++j) {
        auto s = text.substr(0, text.size() - j) + (j % 3 == 0   ? "!"
                                                    : j % 3 == 1 ? "!!abc!"
                                                                 : "#");
        size_t start = rng() % 47;
        Capture out;
        execute(p, s, Mode::search, start, scratch.data(), &out);
        auto got = native->search_from(s, start)[0];
        if (got != out || (out && got->data() != out->data())) {
          std::cerr << "Cycle mismatch in " << pattern << " with unit " << unit
                    << '\n';
          return 1;
        }
        ++n;
      }
    }
  }
  std::cout << n << " differential checks passed\n";
}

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
    auto re = rexc::compile(pat, rexc::Backend::portable);
    if (!re) {
      std::cerr << "Failed to compile generated pattern " << pat << '\n';
      return 1;
    }
    auto p = Compiler{pat}.build();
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
        ++n;
        for (size_t g = 0; g < p.names.size(); g++)
          if (got[g] != out[g] || (out[g] && out[g]->data() != got[g]->data())) {
            std::cerr << pat << " input '" << s << "' start " << start
                      << " mode " << int(mode) << " group " << g << '\n';
            return 1;
          }
      }
    }
  }
  std::cout << n << " differential checks passed\n";
}

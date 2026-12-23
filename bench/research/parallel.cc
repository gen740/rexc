#include <algorithm>
#include <random>
#include <rexc/experimental/engines.hh>
#include <string>
#include <string_view>
#include <vector>

#include "time.hh"
using View = std::string_view;
using namespace research;

int main() {
  View pattern = "(?:a|b|cd)*abcd";
  rexc::experimental::ChunkDfa d(pattern);
  auto re = rexc::bytes::compile(pattern);
  std::string text;
  for (int i = 0; i < 32768; ++i) text += "abcd";
  for (int i = 0; i < 384; ++i) {
    auto v = text.substr(0, i);
    if (d.test(v) != re->test(v)) std::abort();
    v.insert(i / 2, 1, char(i));
    if (d.test(v) != re->test(v)) std::abort();
  }
  measure("default-dfa", text.size(), 1, [&] { return re->test(text); });
  measure("chunk-dfa", text.size(), 1, [&] { return d.test(text); });
  std::mt19937 rng(74);
  for (int n : {100, 1000}) {
    std::vector<std::string> dict(n, std::string(9, ' '));
    for (auto& w : dict)
      for (auto& c : w) c = char('A' + rng() % 26);
    rexc::experimental::Dictionary f(dict);
    auto reference = [&](View s) {
      auto best = View::npos;
      for (const auto& word : dict) best = std::min(best, s.find(word));
      return best;
    };
    for (int i = 0; i < 1000; ++i) {
      std::string s(rng() % 128, ' ');
      for (auto& c : s) c = char(rng() % 256);
      if (i % 2) s.insert(rng() % (1 + s.size()), dict[rng() % n]);
      if (f.find(s) != reference(s)) std::abort();
    }
    for (int mixed : {0, 1}) {
      std::string s(131072, ' ');
      for (auto& c : s) c = char((mixed ? 'A' : 'a') + rng() % 26);
      s += dict.back();
      std::string label = std::to_string(n) + (mixed ? "-dense" : "-sparse");
      auto expected = reference(s);
      measure("fat-" + label, s.size(), expected, [&] { return f.find(s); });
    }
  }
}

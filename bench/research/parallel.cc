#include <random>
#include <rexc/experimental.hh>

#include "time.hh"
using namespace rexc::experimental::impl;
using namespace research;

int main() {
  View pattern = "(?:a|b|cd)*abcd";
  auto p = Compiler{pattern}.build();
  Parallel d(p);
  auto re = rexc::bytes::compile(pattern);
  std::string text;
  for (int i = 0; i < 32768; ++i) text += "abcd";
  for (int i = 0; i < 384; ++i) {
    auto v = text.substr(0, i);
    if (d.test(v) != test(p, v)) std::abort();
    v.insert(i / 2, 1, char(i));
    if (d.test(v) != test(p, v)) std::abort();
  }
  measure("dfa-table", text.size(), 1, [&] { return test(p, text); });
  measure("default-dfa", text.size(), 1, [&] { return re->test(text); });
  measure("chunk-dfa", text.size(), 1, [&] { return d.test(text); });
  std::mt19937 rng(74);
  for (int n : {100, 1000}) {
    std::vector<std::string> dict(n, std::string(9, ' '));
    for (auto& w : dict)
      for (auto& c : w) c = char('A' + rng() % 26);
    Fat f(dict);
    for (int i = 0; i < 1000; ++i) {
      std::string s(rng() % 128, ' ');
      for (auto& c : s) c = char(rng() % 256);
      if (i % 2) s.insert(rng() % (1 + s.size()), dict[rng() % n]);
      if (f.find(s) != f.scalar(s)) std::abort();
    }
    for (int mixed : {0, 1}) {
      std::string s(131072, ' ');
      for (auto& c : s) c = char((mixed ? 'A' : 'a') + rng() % 26);
      s += dict.back();
      std::string label = std::to_string(n) + (mixed ? "-dense" : "-sparse");
      auto expected = f.scalar(s);
      measure("indexed-" + label, s.size(), expected,
              [&] { return f.scalar(s); });
      measure("raw-fat-" + label, s.size(), expected,
              [&] { return f.find(s, false); });
      measure("fat-" + label, s.size(), expected, [&] { return f.find(s); });
    }
  }
}

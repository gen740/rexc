#include <rexc/experimental/engines.hh>
#include <string>
#include <string_view>

#include "time.hh"
using View = std::string_view;
using namespace research;

int main() {
  View pattern = "ab[0-9]+:[a-z]+!";
  rexc::experimental::LoopDfa loop(pattern);
  auto ref = rexc::bytes::compile(pattern);
  std::string s =
      "ab" + std::string(65536, '3') + ":" + std::string(65536, 'r') + "!";
  measure("default-test", s.size(), 1, [&] { return ref->test(s); });
  std::string small = "ab123:four!";
  measure("default-short", small.size(), 1, [&] { return ref->test(small); });
  measure("loop-simd", s.size(), 1, [&] { return loop.test(s); });
  measure("loop-short", small.size(), 1, [&] { return loop.test(small); });
  for (int i = 0; i < 256; ++i) {
    std::string t = "ab" + std::string(32 + i % 32, '0') + char(i) + ":foo!";
    if (loop.test(t) != ref->test(t)) std::abort();
  }
}

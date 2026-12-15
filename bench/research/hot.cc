#include <random>
#include <rexc/experimental.hh>

#include "time.hh"
using namespace rexc::experimental::impl;
using namespace research;

int main() {
  View pattern = "ab[0-9]+:[a-z]+!";
  Lazy l(pattern);
  auto ref = rexc::bytes::compile(pattern);
  std::string s =
      "ab" + std::string(65536, '3') + ":" + std::string(65536, 'r') + "!";
  measure("default-test", s.size(), 1, [&] { return ref->test(s); });
  std::string small = "ab123:four!";
  measure("default-short", small.size(), 1, [&] { return ref->test(small); });
  for (auto m : {Lazy::scalar, Lazy::simd, Lazy::jit}) {
    for (int i = 0; i < 10; ++i)
      if (!l.test(s, m)) std::abort();
    if (m == Lazy::jit &&
        std::count_if(l.states.begin(), l.states.end(),
                      [](auto& q) { return !!q->native.image; }) != 2)
      std::abort();
    measure(m == Lazy::scalar ? "lazy"
            : m == Lazy::simd ? "loop-simd"
                              : "hot-jit",
            s.size(), 1, [&] { return l.test(s, m); });
    measure(m == Lazy::scalar ? "lazy-short"
            : m == Lazy::simd ? "loop-short"
                              : "hot-short",
            small.size(), 1, [&] { return l.test(small, m); });
    for (int i = 0; i < 256; ++i) {
      std::string t = "ab" + std::string(32 + i % 32, '0') + char(i) + ":foo!";
      if (l.test(t, m) != ref->test(t)) std::abort();
    }
  }
}

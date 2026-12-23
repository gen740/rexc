#include <array>
#include <chrono>
#include <iostream>
#include <rexc/bytes.hh>
#include <string_view>

using namespace std::literals;

template <class F>
void measure(std::string_view label, F fn) {
  constexpr auto inputs =
      std::array{"2026-12-14"sv, "2024-11-30"sv, "x026-02-28"sv, "2001-12-3x"sv};
  constexpr int rounds = 1000000;
  unsigned hits = 0;
  auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < rounds; ++i) {
    auto text = inputs[i % inputs.size()];
#if defined(__clang__) || defined(__GNUC__)
    asm volatile("" : : "r"(text.data()) : "memory");
#endif
    hits += fn(text);
  }
  auto elapsed = std::chrono::steady_clock::now() - start;
  std::cout << label << "  "
            << std::chrono::duration<double, std::nano>(elapsed).count() / rounds
            << " ns/op  hits=" << hits << '\n';
}

int main() {
  constexpr rexc::Literal pattern =
      R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))";
  constexpr auto date = rexc::bytes::regex<pattern>;
  auto dynamic = rexc::bytes::compile(pattern.view());
  if (!dynamic) return 1;
  std::cout << "native DFA " << (dynamic->jit_status() == rexc::JitStatus::ready)
            << '\n';
  measure("static test", [&](auto s) { return date.test(s); });
  measure("dynamic test", [&](auto s) { return dynamic->test(s); });
  measure("static year", [&](auto s) {
    return date.match(s).template group<"year">() == "2026";
  });
  measure("dynamic year",
          [&](auto s) { return dynamic->match(s)["year"] == "2026"; });
}

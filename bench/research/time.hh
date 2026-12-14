#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace research {

template <class F>
void measure(std::string_view label, size_t bytes, size_t expected, F fn) {
  using Clock = std::chrono::steady_clock;
  std::array<double, 7> samples{};
  if (fn() != expected) {
    std::cerr << label << " incorrect result\n";
    std::abort();
  }
  size_t loops = 1;
  auto elapsed = [&] {
    auto begin = Clock::now();
    for (size_t i = 0; i < loops; ++i) {
      size_t value = fn();
      asm volatile("" : "+r"(value) : : "memory");
      if (value != expected) std::abort();
    }
    return std::chrono::duration<double, std::nano>(Clock::now() - begin)
        .count();
  };
  while (elapsed() < 3000000) loops *= 2;
  for (auto& t : samples) t = elapsed() / loops;
  std::sort(samples.begin(), samples.end());
  std::cout << label << ',' << bytes << ',' << expected << ',' << samples[3]
            << '\n';
}

}  // namespace research

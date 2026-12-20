#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>

namespace edges {

template <std::size_t N>
void measure_rounds(const std::string_view (&engines)[N], const auto& expected,
                    auto dispatch, auto prefix) {
  using namespace std::chrono;
  using std::size_t;
  std::array<size_t, N> loops;
  loops.fill(1);
  std::array<double, 7> samples[N];
  auto turn = [&](int id, int round) {
    auto batch = [&](auto call) {
      if (call() != expected)
        throw std::runtime_error(std::string(engines[id]) +
                                 " unexpected result");
      auto time = [&] {
        auto start = steady_clock::now();
        for (size_t i = 0; i < loops[id]; i++) {
          auto out = call();
          asm volatile("" ::"m"(out) : "memory");
        }
        return duration<double, std::nano>(steady_clock::now() - start).count();
      };
      if (round < 0) {
        while (time() < 1e6) loops[id] *= 2;
      } else
        samples[id][round] = time() / loops[id];
    };
    dispatch(id, batch);
  };
  int order[N];
  std::iota(order, order + N, 0);
  std::mt19937 random(740);
  for (int round = -1; round < 7; round++) {
    if (round <= 0 || round % N == 0)
      std::shuffle(order, order + N, random);
    else
      std::rotate(order, order + 1, order + N);
    for (int id : order) turn(id, round);
  }
  for (size_t i = 0; i < N; ++i) {
    auto times = samples[i];
    std::sort(times.begin(), times.end());
    prefix();
    std::cout << ',' << engines[i] << ',' << times[3];
    for (auto value : samples[i]) std::cout << ',' << value;
    std::cout << '\n';
  }
}

}  // namespace edges

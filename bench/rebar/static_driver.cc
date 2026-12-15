#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

std::size_t search(std::string_view);

int main(int argc, char** argv) {
  if (argc != 3) return 1;
  std::ifstream file(argv[1], std::ios::binary);
  std::string text{std::istreambuf_iterator<char>(file), {}};
  auto expected = std::stoull(argv[2]);
  auto actual = search(text);
  if (!file || actual != expected) {
    std::cerr << "expected " << expected << ", got " << actual;
    return 3;
  }
  using Clock = std::chrono::steady_clock;
  std::cout.precision(12);
  std::size_t loops = 1;
  for (int i = 0; i < 7;) {
    std::size_t sum = 0;
    auto start = Clock::now();
    for (std::size_t j = 0; j < loops; ++j) sum += search(text);
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() -
                                                                   start)
                  .count();
    if (sum != expected * loops) return 3;
    if (!i && ns < 1000000) {
      loops *= 2;
      continue;
    }
    std::cout << double(ns) / loops << '\n';
    ++i;
  }
}

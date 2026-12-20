// Instantiate each distinct static pattern from the same fixtures used
// by the runtime driver. Octal escapes also preserve NULs and newlines.
#include <iomanip>
#include <iostream>
#include <set>

#include "corpora.hh"

int main() {
  std::set<std::pair<bool, std::string_view>> patterns;
  for (auto corpus : edges::corpora)
    for (const auto& c : corpus.make()) patterns.emplace(c.bytes, c.pattern);
  for (auto [bytes, pattern] : patterns) {
    std::cout << "if (try_pattern<" << std::boolalpha << bytes << ", \"";
    for (unsigned char c : pattern)
      std::cout << '\\' << std::setfill('0') << std::setw(3) << std::oct
                << unsigned(c);
    std::cout << "\">(c)) return;\n";
  }
}

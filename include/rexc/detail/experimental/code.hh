#pragma once
#include <initializer_list>

#include "../program.hh"

namespace rexc::experimental::impl {

using namespace rexc::detail;

struct Code {
  enum Condition { equal, different, exhausted };

  std::vector<unsigned char> code;

  void emit(std::initializer_list<unsigned char> x) {
    code.insert(code.end(), x);
  }

  void word(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) code.push_back((v >> (8 * i)) & 255);
  }
};

}  // namespace rexc::experimental::impl

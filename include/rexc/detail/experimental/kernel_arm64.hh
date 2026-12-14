#pragma once
#include <algorithm>
#include <cstring>

#include "code.hh"

namespace rexc::experimental::impl {

struct Arm64Code : Code {
  void begin() {
    word(0xd2800004);  // mov x4,#0
  }

  size_t branch(Condition c) {
    word(0x54000000u + unsigned(c));
    return code.size() - 4;
  }

  void patch(size_t at, size_t target) {
    auto delta = std::int32_t(target) - std::int32_t(at);
    std::uint32_t v = 0;
    std::memcpy(&v, code.data() + at, 4);
    v |= ((std::uint32_t(delta / 4) & 0x7ffff) << 5);
    std::memcpy(code.data() + at, &v, 4);
  }

  size_t end_check() {
    word(0xeb01009f);
    return branch(exhausted);
  }

  void increment() { word(0x91000484); }

  // Returns the branch condition that means 'not a member'.
  Condition predicate(unsigned table, int literal = -1) {
    if (table >= 16 || literal > 255) throw rexc::Error{0, "native table limit"};
    word(0x38646805);  // ldrb w5,[x0,x4]
    if (literal < 0) {
      word(0x8b050045);  // add x5,x2,x5
      word(0x394000a5 | (table << 18));
    }
    word(0x710000bf | (unsigned(std::max(literal, 0)) << 10));
    return literal < 0 ? equal : different;
  }

  void save(unsigned slot) {
    if (slot >= 66) throw rexc::Error{0, "native tag limit"};
    word(0xf9000064 | (slot << 10));
  }

  void finish(int result = -1) {
    word(result < 0 ? 0xaa0403e0 : result ? 0xd2800020 : 0xd2800000);
    word(0xd65f03c0);
  }
};

}  // namespace rexc::experimental::impl

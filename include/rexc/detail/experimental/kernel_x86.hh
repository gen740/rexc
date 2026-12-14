#pragma once
#include <algorithm>
#include <cstring>

#include "code.hh"

namespace rexc::experimental::impl {

struct X86Code : Code {
  void begin() {
    emit({0x31, 0xc0});  // xor eax,eax
  }

  size_t branch(Condition c) {
    emit({0x0f, static_cast<unsigned char>(c == equal       ? 0x84
                                           : c == different ? 0x85
                                                            : 0x83)});
    word(0);
    return code.size() - 4;
  }

  void patch(size_t at, size_t target) {
    auto delta = std::int32_t(target) - std::int32_t(at);
    auto v = std::uint32_t(delta - 4);
    std::memcpy(code.data() + at, &v, 4);
  }

  size_t end_check() {
    emit({0x48, 0x39, 0xf0});
    return branch(exhausted);
  }

  void increment() { emit({0x48, 0xff, 0xc0}); }

  // Returns the branch condition that means 'not a member'.
  Condition predicate(unsigned table, int literal = -1) {
    if (table >= 16 || literal > 255) throw rexc::Error{0, "native table limit"};
    if (literal < 0) {
      emit({0x44, 0x0f, 0xb6, 0x04, 0x07, 0x42, 0x80, 0xbc, 0x02});
      word(table * 256);
      emit({0});
    } else
      emit({0x80, 0x3c, 0x07, static_cast<unsigned char>(literal)});
    return literal < 0 ? equal : different;
  }

  void save(unsigned slot) {
    if (slot >= 66) throw rexc::Error{0, "native tag limit"};
    emit({0x48, 0x89, 0x81});
    word(slot * 8);
  }

  void finish(int result = -1) {
    if (result >= 0) {
      emit({0xb8});
      word(result);
    }
    emit({0xc3});
  }
};

}  // namespace rexc::experimental::impl

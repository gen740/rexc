#pragma once
#include <algorithm>
#include <cstring>
#include <iterator>

#include "../engine/direct.hh"
#include "jit_code.hh"

namespace rexc::detail::x86 {

// System V AMD64. rdi addresses the next byte, rsi holds the remaining
// size and eax is the only scratch register. All branches stay in the image.
template <size_t Bytes>
struct Emitter {
  static constexpr size_t capacity = Bytes;
  using Byte = std::uint8_t;

  struct Fix {
    std::uint16_t at, target;
  };

  Byte* dst;
  static_assert(capacity > 0 && capacity <= UINT16_MAX);
  size_t used = 0, count = 0, bound = 0;
  std::uint16_t labels[514];
  Fix fixes[(capacity + 4) / 5];  // minimum five bytes per branch

  explicit Emitter(void* p) : dst(static_cast<Byte*>(p)) {
    emit(0xf3, 0x0f, 0x1e, 0xfa);  // endbr64
  }

  static constexpr Byte trap = 0xcc;

  void put(unsigned b) {
    if (used < capacity) dst[used++] = static_cast<Byte>(b);
  }

  template <class... T>
  void emit(T... bytes) {
    (put(bytes), ...);
  }

  void branch(unsigned cc, size_t target) {
    if (used >= capacity || target >= std::size(labels) ||
        count >= std::size(fixes)) {
      used = capacity;
      return;
    }
    if (cc)
      emit(0x0f, cc);
    else
      put(0xe9);
    fixes[count++] = {static_cast<std::uint16_t>(used),
                      static_cast<std::uint16_t>(target)};
    emit(0, 0, 0, 0);
  }

  size_t finish(size_t states) {
    if (states > std::size(labels) - 2 || states != bound || used >= capacity ||
        count > std::size(fixes))
      return 0;
    labels[states + 1] = used;
    emit(0xb8, 1, 0, 0, 0, 0xc3);  // return true
    labels[states] = used;
    emit(0x31, 0xc0, 0xc3);
    if (used >= capacity) return 0;
    for (size_t i = 0; i < count; ++i) {
      auto [at, target] = fixes[i];
      std::uint32_t rel;
      if (at > used || used - at < 4 || target > states + 1 ||
          labels[target] >= used ||
          !displacement<32>(at + 4, labels[target], rel))
        return 0;
      for (int b = 0; b < 4; ++b) dst[at + b] = rel >> (8 * b);
    }
    return used;
  }

  void range(Direct::Range r, unsigned pos, size_t fail) {
    if (pos > 127 || r.lo > r.hi) {
      used = capacity;
      return;
    }
    if (r.lo == r.hi) {
      emit(0x80, 0x7f, pos, r.lo);  // cmp byte [rdi+pos],imm8
      branch(0x85, fail);
    } else {
      emit(0x0f, 0xb6, 0x47, pos);  // movzx eax,byte [rdi+pos]
      if (r.lo) emit(0x2c, r.lo);   // sub al,lo
      emit(0x3c, r.hi - r.lo);
      branch(0x87, fail);  // ja
    }
  }

  static constexpr size_t byte_capacity = Bytes;

  void check_length(size_t n) {
    emit(0x48, 0x83, 0xfe, n);  // cmp rsi,length
    branch(0x85, 0);
  }

  std::uint16_t predicate(unsigned pos, Bits set) {
    Starts pair(set);
    if (pair.a >= 0 && pair.b < 0) {
      emit(0x80, 0x7f, pos, pair.a);
      branch(0x85, 0);
      return 0;
    }
    emit(0x0f, 0xb6, 0x47, pos);  // movzx eax,byte [rdi+pos]
    if (pair.a >= 0 && (pair.a ^ pair.b) == 32) {
      emit(0x0c, 32, 0x3c, pair.b);  // or al,32; cmp al,imm8
      branch(0x85, 0);
      return 0;
    }
    // BT takes a bit-string index. Zero extension bounds it to 0..255.
    emit(0x48, 0x0f, 0xa3, 0x05);  // bt [rip+disp32],rax
    auto ref = used;
    emit(0, 0, 0, 0);
    branch(0x83, 0);  // jnc
    return static_cast<std::uint16_t>(ref);
  }

  void bind_table(size_t at, size_t byte) {
    std::uint32_t rel = static_cast<std::uint32_t>(byte - at - 4);
    std::memcpy(dst + at, &rel, 4);
  }

  size_t fixed(const Direct& p) {
    if (p.length > std::size(p.ranges) || p.length > 127 ||
        (p.run && p.length > 1))
      return 0;
    if (p.run) {
      emit(0x48, 0x85, 0xf6);  // test rsi,rsi
      branch(0x84, p.length ? 1 : 2);
      labels[0] = used;
      bound = 1;
      range(p.ranges[0], 0, 1);
      emit(0x48, 0xff, 0xc7, 0x48, 0xff, 0xce);  // inc rdi; dec rsi
      branch(0x85, 0);
      return finish(1);
    }
    check_length(p.length);
    for (unsigned i = 0; i < p.length;) {
      unsigned n = 0;
      while (n < 4 && i + n < p.length &&
             p.ranges[i + n].lo == p.ranges[i + n].hi)
        ++n;
      if (n == 4) {
        emit(0x81, 0x7f, i);  // cmp dword [rdi+i],imm32
        for (unsigned j = 0; j < 4; ++j) put(p.ranges[i++].lo);
        branch(0x85, 0);
      } else {
        range(p.ranges[i], i, 0);
        ++i;
      }
    }
    return finish(0);
  }

  size_t dfa(const Program& p) {
    auto done = p.rows.size();
    unsigned ends[256]{};
    if (done > std::size(labels) - 2 || !native_rows(p, ends)) return 0;
    for (size_t i = 0; i < done; ++i) {
      if (used >= capacity) return 0;
      labels[i] = used;
      ++bound;
      auto row = p.edges.data() + i * p.width;
      emit(0x48, 0x85, 0xf6);
      branch(0x84, done + p.rows[i].accept);
      emit(0x8a, 0x07, 0x48, 0xff, 0xc7, 0x48, 0xff,
           0xce);  // mov al,[rdi]; inc rdi; dec rsi
      for (int j = 0; j + 1 < p.width; ++j)
        if (row[j] != row[j + 1]) {
          emit(0x3c, ends[j]);   // cmp al,imm8
          branch(0x86, row[j]);  // jbe
        }
      branch(0, row[p.width - 1]);
    }
    return finish(done);
  }
};

struct LoopEmitter : KernelCode {
  void begin() {
    emit({0xf3, 0x0f, 0x1e, 0xfa});  // endbr64
    emit({0x31, 0xc0});              // xor eax,eax
  }

  size_t branch(Condition c) {
    emit({0x0f, static_cast<unsigned char>(c == equal       ? 0x84
                                           : c == different ? 0x85
                                           : c == below     ? 0x82
                                                            : 0x83)});
    word(0);
    return failed ? View::npos : code.size() - 4;
  }

  void patch(size_t at, size_t target) {
    std::uint32_t v;
    if (!patchable(at, target) || !displacement<32>(at + 4, target, v)) {
      failed = true;
      return;
    }
    std::memcpy(code.data() + at, &v, 4);
  }

  size_t end_check() {
    emit({0x48, 0x39, 0xf0});
    return branch(exhausted);
  }

  void repeat(size_t target) {
    emit({0x48, 0x39, 0xf0});
    patch(branch(below), target);
  }

  size_t need(unsigned width) {
    if (width > 4095) {
      failed = true;
      return View::npos;
    }
    emit({0x49, 0x89, 0xf0, 0x49, 0x29, 0xc0, 0x49, 0x81, 0xf8});
    word(width);
    return branch(below);
  }

  void increment() { emit({0x48, 0xff, 0xc0}); }

  // Returns the branch condition that means 'not a member'.
  Condition predicate(unsigned table, int literal = -1) {
    if (table >= 16 || literal > 255) {
      failed = true;
      return equal;
    }
    if (literal < 0) {
      emit({0x44, 0x0f, 0xb6, 0x04, 0x07, 0x42, 0x80, 0xbc, 0x02});
      word(table * 256);
      emit({0});
    } else
      emit({0x80, 0x3c, 0x07, static_cast<unsigned char>(literal)});
    return literal < 0 ? equal : different;
  }

  void save(unsigned slot, unsigned slots = inline_tags) {
    if (slots > 2 * Names::compact || slot >= slots) {
      failed = true;
      return;
    }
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

}  // namespace rexc::detail::x86

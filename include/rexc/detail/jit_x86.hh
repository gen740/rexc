#pragma once
#include <algorithm>
#include <iterator>

#include "direct.hh"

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
  size_t used = 0, count = 0;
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
    if (used >= capacity) return;
    if (cc)
      emit(0x0f, cc);
    else
      put(0xe9);
    if (count == std::size(fixes)) {
      used = capacity;
      return;
    }
    fixes[count++] = {static_cast<std::uint16_t>(used),
                      static_cast<std::uint16_t>(target)};
    emit(0, 0, 0, 0);
  }

  size_t finish(size_t states) {
    labels[states + 1] = used;
    emit(0xb8, 1, 0, 0, 0, 0xc3);  // return true
    labels[states] = used;
    emit(0x31, 0xc0, 0xc3);
    if (used >= capacity) return 0;
    for (size_t i = 0; i < count; ++i) {
      auto [at, target] = fixes[i];
      auto rel = std::uint32_t(labels[target]) - at - 4;
      for (int b = 0; b < 4; ++b) dst[at + b] = rel >> (8 * b);
    }
    return used;
  }

  void range(Direct::Range r, unsigned pos, size_t fail) {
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

  size_t fixed(const Direct& p) {
    if (p.run) {
      emit(0x48, 0x85, 0xf6);  // test rsi,rsi
      branch(0x84, p.length ? 1 : 2);
      labels[0] = used;
      range(p.ranges[0], 0, 1);
      emit(0x48, 0xff, 0xc7, 0x48, 0xff, 0xce);  // inc rdi; dec rsi
      branch(0x85, 0);
      return finish(1);
    }
    emit(0x48, 0x83, 0xfe, p.length);  // cmp rsi,length
    branch(0x85, 0);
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
    if (done > 512) return 0;
    unsigned ends[256];
    for (unsigned i = 0; i < 255; ++i)
      if (p.classes[i] != p.classes[i + 1]) ends[p.classes[i]] = i;
    for (size_t i = 0; i < done; ++i) {
      if (used >= capacity) return 0;
      labels[i] = used;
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

}  // namespace rexc::detail::x86

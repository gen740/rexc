#pragma once
#include <algorithm>
#include <cstring>

#include "../engine/direct.hh"
#include "jit_code.hh"

namespace rexc::detail::arm64 {

using Word = std::uint32_t;

// Templates use x0 for the input, x1 for its length and x2/x3/x4 as scratch.
// Branch immediates are patched after the labels have been bound.
constexpr Word ne = 0x54000001, hi = 0x54000008, ls = 0x54000009,
               jump = 0x14000000;
constexpr Word length_check[] = {0xf100003f, ne};  // cmp x1, #len; b.ne
constexpr Word byte_check[] = {0x39400002, 0x7100005f, ne};  // ldrb; cmp; b.ne
constexpr Word range_check[] = {0x39400002, 0x51000042, 0x7100005f,
                                hi};  // ldrb; sub; cmp; b.hi
constexpr Word step[] = {0x38401402,
                         0xd1000421};  // ldrb w2,[x0],#1; sub x1,x1,#1
constexpr Word success[] = {0x52800020, 0xd65f03c0};  // mov w0,#1; ret
constexpr Word failure[] = {0x52800000, 0xd65f03c0};  // mov w0,#0; ret

template <size_t Bytes>
struct Emitter {
  static constexpr size_t capacity = Bytes / sizeof(Word);

  struct Patch {
    std::uint16_t at, target;
  };

  Word* dst;
  static_assert(capacity > 0 && capacity <= UINT16_MAX);
  size_t used = 0, count = 0, bound = 0;
  std::uint16_t labels[514];
  Patch patches[capacity];

  explicit Emitter(void* mem) : dst(static_cast<Word*>(mem)) {}

  static constexpr Word trap = 0xd4200000u;

  void put(Word w) {
    if (used < capacity) dst[used++] = w;
  }

  template <size_t N>
  void block(const Word (&words)[N]) {
    for (auto w : words) put(w);
  }

  void branch(Word opcode, size_t target) {
    if (used >= capacity || target >= std::size(labels) ||
        count >= std::size(patches)) {
      used = capacity;
      return;
    }
    patches[count++] = {static_cast<std::uint16_t>(used),
                        static_cast<std::uint16_t>(target)};
    put(opcode);
  }

  size_t finish(size_t done) {
    if (done > std::size(labels) - 2 || done != bound || used >= capacity ||
        count > std::size(patches))
      return 0;
    labels[done + 1] = used;
    block(success);
    labels[done] = used;
    block(failure);
    if (used >= capacity) return 0;
    for (size_t i = 0; i < count; ++i) {
      auto [at, target] = patches[i];
      if (at >= used || target > done + 1 || labels[target] >= used) return 0;
      Word delta;
      if (dst[at] == jump) {
        if (!displacement<26>(at, labels[target], delta)) return 0;
        dst[at] |= delta;
      } else {
        if (!displacement<19>(at, labels[target], delta)) return 0;
        dst[at] |= delta << 5;
      }
    }
    return used * sizeof(Word);
  }

  // LDUR permits unaligned loads. The full-length guard dominates every
  // access, and the last chunk is never rounded up to a wider load.
  void literal(const Direct& plan, unsigned pos, unsigned width) {
    if (pos > 255 || (width != 2 && width != 4 && width != 8) ||
        pos > std::size(plan.ranges) || width > std::size(plan.ranges) - pos) {
      used = capacity;
      return;
    }
    Word load = width == 8 ? 0xf8400002 : width == 4 ? 0xb8400002 : 0x78400002;
    put(load | (pos << 12));  // ldur x2/w2 or ldurh w2, [x0,#pos]
    for (unsigned i = 0; i < width; i += 2) {
      Word value =
          plan.ranges[pos + i].lo | (Word(plan.ranges[pos + i + 1].lo) << 8);
      if (i == 0 || value)
        put((i ? 0xf2800003u : 0xd2800003u) | ((i / 2) << 21) |
            (value << 5));  // movz/movk x3
    }
    put(0xeb03005f);  // cmp x2,x3
    branch(ne, 0);
  }

  // The empty input succeeds for * and fails for +. The loop consumes
  // exactly one byte per iteration, using the remaining length as counter.
  size_t repeated(const Direct& plan) {
    auto [lo, high] = plan.ranges[0];
    branch(0xb4000001, plan.length ? 1 : 2);  // cbz x1, result
    labels[0] = used;
    bound = 1;
    put(step[0]);
    if (lo) put(range_check[1] | (Word(lo) << 10));
    put(range_check[2] | (Word(high - lo) << 10));
    branch(hi, 1);
    put(0xf1000421);  // subs x1,x1,#1
    branch(ne, 0);
    return finish(1);
  }

  static constexpr size_t byte_capacity = Bytes;

  void check_length(size_t n) {
    put(length_check[0] | (Word(n) << 10));
    branch(ne, 0);
  }

  // Noncontiguous sets select one 64-bit word by the high two bits.
  // The variable shift uses the low six bits of the input byte.
  std::uint16_t predicate(unsigned pos, Bits set) {
    put(byte_check[0] | (pos << 10));
    Starts pair(set);
    if (pair.a >= 0 && (pair.b < 0 || (pair.a ^ pair.b) == 32)) {
      if (pair.b >= 0) put(0x321b0042);  // orr w2,w2,#32
      put(byte_check[1] | (Word(pair.b < 0 ? pair.a : pair.b) << 10));
      branch(ne, 0);
      return 0;
    }
    auto ref = used;
    put(0x10000003);        // adr x3, table
    put(0x53067c44);        // lsr w4,w2,#6
    put(0xf8647863);        // ldr x3,[x3,x4,lsl #3]
    put(0x9ac22463);        // lsr x3,x3,x2
    put(0xf240007f);        // tst x3,#1
    branch(0x54000000, 0);  // b.eq
    return static_cast<std::uint16_t>(ref);
  }

  void bind_table(size_t at, size_t byte) {
    // Both addresses are word aligned and within one 16 KiB image.
    dst[at] |= Word(byte / 4 - at) << 5;
  }

  size_t fixed(const Direct& plan) {
    if (plan.length > std::size(plan.ranges) || plan.length > 4095 ||
        (plan.run && plan.length > 1))
      return 0;
    if (plan.run) return repeated(plan);
    check_length(plan.length);
    for (unsigned pos = 0; pos < plan.length;) {
      auto [lo, high] = plan.ranges[pos];
      if (lo == high) {
        unsigned n = 1;
        while (n < 8 && pos + n < plan.length &&
               plan.ranges[pos + n].lo == plan.ranges[pos + n].hi)
          ++n;
        if (n >= 2) {
          unsigned width = n >= 8 ? 8 : n >= 4 ? 4 : 2;
          literal(plan, pos, width);
          pos += width;
          continue;
        }
        put(byte_check[0] | (pos << 10));
        put(byte_check[1] | (Word(lo) << 10));
        branch(byte_check[2], 0);
      } else {
        put(range_check[0] | (pos << 10));
        if (lo) put(range_check[1] | (Word(lo) << 10));
        put(range_check[2] | (Word(high - lo) << 10));
        branch(range_check[3], 0);
      }
      ++pos;
    }
    return finish(0);
  }

  size_t dfa(const Program& p) {
    size_t done = p.rows.size();
    unsigned ends[256]{};
    if (done > std::size(labels) - 2 || !native_rows(p, ends)) return 0;
    for (size_t i = 0; i < done; ++i) {
      if (used >= capacity) return 0;
      labels[i] = used;
      ++bound;
      auto first = p.edges.data() + i * p.width;
      if (!p.rows[i].accept && std::all_of(first, first + p.width,
                                           [&](auto dst) { return dst == i; })) {
        branch(jump, done);
        continue;
      }
      branch(0xb4000001, done + p.rows[i].accept);  // cbz x1,result
      block(step);
      for (int j = 0; j + 1 < p.width; ++j) {
        auto to = first[j];
        if (to == first[j + 1]) continue;
        put(0x7100005f | (ends[j] << 10));  // cmp w2,#c
        branch(ls, to);
      }
      branch(jump, first[p.classes[255]]);
    }
    return finish(done);
  }
};

struct LoopEmitter : KernelCode {
  void begin() {
    word(0xd2800004);  // mov x4,#0
  }

  size_t branch(Condition c) {
    word(0x54000000u + unsigned(c));
    return failed ? View::npos : code.size() - 4;
  }

  void patch(size_t at, size_t target) {
    Word delta;
    if (!patchable(at, target) || (at | target) % 4 ||
        !displacement<19>(at / 4, target / 4, delta)) {
      failed = true;
      return;
    }
    Word v;
    std::memcpy(&v, code.data() + at, 4);
    v |= delta << 5;
    std::memcpy(code.data() + at, &v, 4);
  }

  size_t end_check() {
    word(0xeb01009f);
    return branch(exhausted);
  }

  void repeat(size_t target) {
    word(0xeb01009f);  // cmp x4,x1
    patch(branch(below), target);
  }

  size_t need(unsigned width) {
    if (width > 4095) {
      failed = true;
      return View::npos;
    }
    word(0xcb040025);                  // sub x5,x1,x4
    word(0xf10000bf | (width << 10));  // cmp x5,#width
    return branch(below);
  }

  void increment() { word(0x91000484); }

  // Returns the branch condition that means 'not a member'.
  Condition predicate(unsigned table, int literal = -1) {
    if (table >= 16 || literal > 255) {
      failed = true;
      return equal;
    }
    word(0x38646805);  // ldrb w5,[x0,x4]
    if (literal < 0) {
      word(0x8b050045);  // add x5,x2,x5
      word(0x394000a5 | (table << 18));
    }
    word(0x710000bf | (unsigned(std::max(literal, 0)) << 10));
    return literal < 0 ? equal : different;
  }

  void save(unsigned slot, unsigned slots = inline_tags) {
    if (slots > 2 * Names::compact || slot >= slots) {
      failed = true;
      return;
    }
    word(0xf9000064 | (slot << 10));
  }

  void finish(int result = -1) {
    word(result < 0 ? 0xaa0403e0 : result ? 0xd2800020 : 0xd2800000);
    word(0xd65f03c0);
  }
};

}  // namespace rexc::detail::arm64

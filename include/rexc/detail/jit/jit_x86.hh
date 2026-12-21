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
      // An absorbing state has the same result for every remaining suffix.
      if (std::all_of(row, row + p.width, [&](auto dst) { return dst == i; })) {
        branch(0, done + p.rows[i].accept);
        continue;
      }
      emit(0x48, 0x83, 0xee, 1);                 // sub rsi,1
      branch(0x82, done + p.rows[i].accept);     // jb on empty input
      emit(0x0f, 0xb6, 0x07, 0x48, 0xff, 0xc7);  // movzx eax,[rdi]; inc rdi
      auto compare = [&](unsigned end, bool greater, unsigned target) {
        emit(0x3c, end);                        // cmp al,imm8
        branch(greater ? 0x87 : 0x86, target);  // ja or jbe
      };
      branch(0, native_transitions(row, p.width, i, ends, compare));
    }
    return finish(done);
  }
};

struct LoopEmitter : KernelCode {
  void begin() {
    emit({0xf3, 0x0f, 0x1e, 0xfa, 0x31, 0xc0});  // endbr64; xor eax,eax
  }

  size_t branch(Condition c) {
    emit({0x0f,
          static_cast<unsigned char>(c == equal       ? 0x84
                                     : c == different ? 0x85
                                     : c == below     ? 0x82
                                                      : 0x83),
          0, 0, 0, 0});
    return failed ? View::npos : size() - 4;
  }

  void patch(size_t at, size_t target) {
    std::uint32_t v;
    if (!patchable(at, target) || !displacement<32>(at + 4, target, v)) {
      failed = true;
      return;
    }
    std::memcpy(data() + at, &v, 4);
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
    // cmp r8,imm8 sign extends the immediate.
    if (width < 128)
      emit({0x49, 0x89, 0xf0, 0x49, 0x29, 0xc0, 0x49, 0x83, 0xf8,
            static_cast<unsigned char>(width)});
    else {
      emit({0x49, 0x89, 0xf0, 0x49, 0x29, 0xc0, 0x49, 0x81, 0xf8});
      word(width);
    }
    return branch(below);
  }

  void increment() { emit({0x48, 0xff, 0xc0}); }

  // AVX2 subtracts the input from the biased upper bound, folding each
  // load into VPSUBB. SSE2 subtracts the biased lower bound instead.
  void skip_range(unsigned lo, unsigned hi) {
    if (lo > hi || hi > 255) {
      failed = true;
      return;
    }
    using Byte = unsigned char;

    Byte span = static_cast<Byte>((hi - lo) ^ 128);
#ifdef REXC_DETAIL_AVX2
    // Branch displacements are local to this block. Check two vectors
    // together, then resolve the first failing lane in input order.
    // Only the two byte constants depend on the compiled pattern.
    // clang-format off
    static constexpr Byte loop[] = {
        0x49, 0x89, 0xf0,                    // mov r8,rsi
        0x49, 0x29, 0xc0,                    // sub r8,rax
        0x49, 0x83, 0xf8, 0x10,              // cmp r8,0x10
        0x0f, 0x82, 0x8f, 0x00, 0x00, 0x00,  // jb tail
        0x41, 0xb9, 0x00, 0x00, 0x00, 0x00,  // mov r9d,upper
        0xc4, 0xc1, 0x79, 0x6e, 0xc9,        // vmovd xmm1,r9d
        0xc4, 0xe2, 0x7d, 0x78, 0xc9,        // vpbroadcastb ymm1,xmm1
        0x41, 0xb9, 0x00, 0x00, 0x00, 0x00,  // mov r9d,span
        0xc4, 0xc1, 0x79, 0x6e, 0xd1,        // vmovd xmm2,r9d
        0xc4, 0xe2, 0x7d, 0x78, 0xd2,        // vpbroadcastb ymm2,xmm2
        0x49, 0x83, 0xe8, 0x40,              // sub r8,0x40
        0x72, 0x2a,                          // jb left
        0xc5, 0xf5, 0xf8, 0x04, 0x07,        // wide: vpsubb ymm0,ymm1,[rdi+rax]
        0xc5, 0xf5, 0xf8, 0x5c, 0x07, 0x20,  // vpsubb ymm3,ymm1,[rdi+rax+32]
        0xc5, 0xfd, 0x64, 0xc2,              // vpcmpgtb ymm0,ymm0,ymm2
        0xc5, 0xe5, 0x64, 0xda,              // vpcmpgtb ymm3,ymm3,ymm2
        0xc5, 0xfd, 0xeb, 0xe3,              // vpor ymm4,ymm0,ymm3
        0xc5, 0x7d, 0xd7, 0xcc,              // vpmovmskb r9d,ymm4
        0x45, 0x85, 0xc9,                    // test r9d,r9d
        0x75, 0x2e,                          // jne pair
        0x48, 0x83, 0xc0, 0x40,              // add rax,0x40
        0x49, 0x83, 0xe8, 0x40,              // sub r8,0x40
        0x73, 0xd6,                          // jae wide
        // r8 holds remaining - 64. Adding 48 sets carry if at least
        // 16 bytes remain, leaving remaining - 16 for the narrow loop.
        0x49, 0x83, 0xc0, 0x30,              // left: add r8,48
        0x73, 0x36,                          // jnc done
        0xc5, 0xf1, 0xf8, 0x04, 0x07,        // narrow: vpsubb xmm0,xmm1,[rdi+rax]
        0xc5, 0xf9, 0x64, 0xc2,              // vpcmpgtb xmm0,xmm0,xmm2
        0xc5, 0x79, 0xd7, 0xc8,              // vpmovmskb r9d,xmm0
        0x45, 0x85, 0xc9,                    // test r9d,r9d
        0x75, 0x1d,                          // jne mixed
        0x48, 0x83, 0xc0, 0x10,              // add rax,0x10
        0x49, 0x83, 0xe8, 0x10,              // sub r8,0x10
        0x73, 0xe4,                          // jae narrow
        0xeb, 0x18,                          // jmp done
        0xc5, 0x7d, 0xd7, 0xc8,              // pair: vpmovmskb r9d,ymm0
        0x45, 0x85, 0xc9,                    // test r9d,r9d
        0x75, 0x08,                          // jne mixed
        0x48, 0x83, 0xc0, 0x20,              // add rax,0x20
        0xc5, 0x7d, 0xd7, 0xcb,              // vpmovmskb r9d,ymm3
        0x45, 0x0f, 0xbc, 0xc1,              // mixed: bsf r8d,r9d
        0x4c, 0x01, 0xc0,                    // add rax,r8
        0xc5, 0xf8, 0x77,                    // done: vzeroupper
    };
    // clang-format on
    // Keep the final add/sub/jae and its fallthrough in one 32-byte
    // block. The image base is aligned to at least 64 bytes.
    constexpr size_t update = 86;
    static_assert(loop[update] == 0x48 && loop[update + 8] == 0x73 &&
                  loop[update + 9] == 0xd6);
    if ((size() + update) % 32 >= 22)
      emit({0x66, 0x2e, 0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0});  // nop
    // Patch only the low bytes of the two mov r9d,imm32 operands.
    constexpr size_t upper_at = 18, span_at = 34;
    static_assert(loop[upper_at - 1] == 0xb9 && loop[span_at - 1] == 0xb9);
    auto pos = size();
    if (!append(loop, sizeof(loop))) return;
    data()[pos + upper_at] = static_cast<Byte>(hi + 128);
    data()[pos + span_at] = span;
#else
    Byte lower = static_cast<Byte>(lo + 128);
    auto tail = need(16);
    emit({0x4c, 0x8d, 0x4e,  0xf0,                 // lea r9,[rsi-16]
          0x41, 0xb8, lower, lower, lower, lower,  // mov r8d,lower x4
          0x66, 0x41, 0x0f,  0x6e,  0xc8,          // movd xmm1,r8d
          0x66, 0x0f, 0x70,  0xc9,  0,             // pshufd xmm1,xmm1,0
          0x41, 0xb8, span,  span,  span,  span,   // mov r8d,span x4
          0x66, 0x41, 0x0f,  0x6e,  0xd0,          // movd xmm2,r8d
          0x66, 0x0f, 0x70,  0xd2,  0});           // pshufd xmm2,xmm2,0
    auto top = size();
    emit({0xf3, 0x0f, 0x6f, 0x04, 0x07,  // movdqu xmm0,[rdi+rax]
          0x66, 0x0f, 0xf8, 0xc1,        // psubb xmm0,xmm1
          0x66, 0x0f, 0x64, 0xc2,        // pcmpgtb xmm0,xmm2
          0x66, 0x44, 0x0f, 0xd7, 0xc0,  // pmovmskb r8d,xmm0
          0x45, 0x85, 0xc0});            // test r8d,r8d
    auto mixed = branch(different);
    emit({0x48, 0x83, 0xc0, 0x10});  // add rax,16
    emit({0x49, 0x39, 0xc1});        // cmp r9,rax
    patch(branch(exhausted), top);
    emit({0xeb, 7});  // No full block left. Skip the two instructions below.
    patch(mixed, size());
    // The nonzero rejection mask gives the exact prefix in this block.
    emit({0x45, 0x0f, 0xbc, 0xc0,  // bsf r8d,r8d
          0x4c, 0x01, 0xc0});      // add rax,r8
    patch(tail, size());
#endif
  }

#ifdef REXC_DETAIL_AVX2
  // A negated literal stops at the first equal byte.
  void skip_except(unsigned char byte) {
    // clang-format off
    static constexpr unsigned char loop[] = {
        0x49, 0x89, 0xf0,                       // mov r8,rsi
        0x49, 0x29, 0xc0,                       // sub r8,rax
        0x49, 0x83, 0xe8, 0x20,                 // sub r8,32
        0x72, 0x34,                             // jb tail
        0x41, 0xb9, 0x00, 0x00, 0x00, 0x00,     // mov r9d,byte
        0xc4, 0xc1, 0x79, 0x6e, 0xc9,           // vmovd xmm1,r9d
        0xc4, 0xe2, 0x7d, 0x78, 0xc9,           // vpbroadcastb ymm1,xmm1
        0xc5, 0xf5, 0x74, 0x04, 0x07,           // top: vpcmpeqb ymm0,ymm1,ymmword ptr [rdi+rax]
        0xc5, 0x7d, 0xd7, 0xc8,                 // vpmovmskb r9d,ymm0
        0x45, 0x85, 0xc9,                       // test r9d,r9d
        0x75, 0x0c,                             // jnz mixed
        0x48, 0x83, 0xc0, 0x20,                 // add rax,32
        0x49, 0x83, 0xe8, 0x20,                 // sub r8,32
        0x73, 0xe8,                             // jae top
        0xeb, 0x07,                             // jmp done
        0x45, 0x0f, 0xbc, 0xc1,                 // mixed: bsf r8d,r9d
        0x4c, 0x01, 0xc0,                       // add rax,r8
        0xc5, 0xf8, 0x77,                       // done: vzeroupper
    };
    // clang-format on
    auto pos = size();
    if (!append(loop, sizeof(loop))) return;
    static_assert(loop[13] == 0xb9);
    data()[pos + 14] = byte;
  }

  // Index the 32-byte bitset with the high five bits of each byte.
  // The low three bits select the bit within that byte of the bitset.
  void skip_set(unsigned table) {
    if (table >= 16) {
      failed = true;
      return;
    }
    // clang-format off
    static constexpr unsigned char loop[] = {
        0x49, 0x89, 0xf2,                       // mov r10,rsi
        0x49, 0x29, 0xc2,                       // sub r10,rax
        0x49, 0x83, 0xea, 0x20,                 // sub r10,32
        0x0f, 0x82, 0x88, 0x00, 0x00, 0x00,     // jb tail
        0xc4, 0xe2, 0x7d, 0x5a, 0x8a, 0x00, 0xfe, 0xff, 0xff, // vbroadcasti128 ymm1,xmmword ptr [rdx+lo]
        0xc4, 0xe2, 0x7d, 0x5a, 0x92, 0x10, 0xfe, 0xff, 0xff, // vbroadcasti128 ymm2,xmmword ptr [rdx+hi]
        0x41, 0xb8, 0x0f, 0x00, 0x00, 0x00,     // mov r8d,15
        0xc4, 0xc1, 0x79, 0x6e, 0xd8,           // vmovd xmm3,r8d
        0xc4, 0xe2, 0x7d, 0x78, 0xdb,           // vpbroadcastb ymm3,xmm3
        0x49, 0xb8, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, // movabs r8,0x8040201008040201
        0xc4, 0xc1, 0xf9, 0x6e, 0xe0,           // vmovq xmm4,r8
        0xc4, 0xe2, 0x7d, 0x59, 0xe4,           // vpbroadcastq ymm4,xmm4
        0xc5, 0xfd, 0xef, 0xc0,                 // vpxor ymm0,ymm0,ymm0
        0xc5, 0xfe, 0x6f, 0x2c, 0x07,           // top: vmovdqu ymm5,ymmword ptr [rdi+rax]
        0xc5, 0xcd, 0x71, 0xd5, 0x03,           // vpsrlw ymm6,ymm5,3
        0xc5, 0xcd, 0xdb, 0xf3,                 // vpand ymm6,ymm6,ymm3
        0xc5, 0xd5, 0xdb, 0xfb,                 // vpand ymm7,ymm5,ymm3
        0xc4, 0xe2, 0x5d, 0x00, 0xff,           // vpshufb ymm7,ymm4,ymm7
        0xc4, 0x62, 0x75, 0x00, 0xc6,           // vpshufb ymm8,ymm1,ymm6
        0xc4, 0xe2, 0x6d, 0x00, 0xf6,           // vpshufb ymm6,ymm2,ymm6
        0xc4, 0xe3, 0x3d, 0x4c, 0xf6, 0x50,     // vpblendvb ymm6,ymm8,ymm6,ymm5
        0xc5, 0xcd, 0xdb, 0xf7,                 // vpand ymm6,ymm6,ymm7
        0xc5, 0xcd, 0x74, 0xf0,                 // vpcmpeqb ymm6,ymm6,ymm0
        0xc5, 0x7d, 0xd7, 0xce,                 // vpmovmskb r9d,ymm6
        0x45, 0x85, 0xc9,                       // test r9d,r9d
        0x75, 0x0c,                             // jnz mixed
        0x48, 0x83, 0xc0, 0x20,                 // add rax,32
        0x49, 0x83, 0xea, 0x20,                 // sub r10,32
        0x73, 0xbe,                             // jae top
        0xeb, 0x07,                             // jmp done
        0x45, 0x0f, 0xbc, 0xc1,                 // mixed: bsf r8d,r9d
        0x4c, 0x01, 0xc0,                       // add rax,r8
        0xc5, 0xf8, 0x77,                       // done: vzeroupper
    };
    // clang-format on
    auto pos = size();
    if (!append(loop, sizeof(loop))) return;
    // Both broadcast operands use signed disp32 relative to the
    // first scalar table. The vectors are stored in reverse table order.
    static_assert(loop[20] == 0x8a && loop[29] == 0x92);
    std::uint32_t lo = 0u - 32u * (table + 1), hi = lo + 16;
    std::memcpy(data() + pos + 21, &lo, sizeof(lo));
    std::memcpy(data() + pos + 30, &hi, sizeof(hi));
  }

#endif

  // Fixed local offsets keep all three scalar branches short.
  void repeat_byte(unsigned char byte, bool negated) {
    emit({0x48, 0x39, 0xf0,        // cmp rax,rsi
          0x73, 0x0e,              // jae exit
          0x80, 0x3c, 0x07, byte,  // top: cmp byte [rdi+rax],byte
          static_cast<unsigned char>(negated ? 0x74 : 0x75),
          0x08,              // je/jne exit
          0x48, 0xff, 0xc0,  // inc rax
          0x48, 0x39, 0xf0,  // cmp rax,rsi
          0x72, 0xf2});      // jb top
  }

  void repeat_set(unsigned table) {
    if (table >= 16) {
      failed = true;
      return;
    }
    emit({0x48, 0x39, 0xf0,              // cmp rax,rsi
          0x73, 0x18,                    // jae exit
          0x44, 0x0f, 0xb6, 0x04, 0x07,  // top: movzx r8d,byte [rdi+rax]
          0x42, 0x80, 0xbc, 0x02, 0,    static_cast<unsigned char>(table),
          0,    0,    0,     // cmp byte [rdx+r8+table*256],0
          0x74, 0x08,        // je exit
          0x48, 0xff, 0xc0,  // inc rax
          0x48, 0x39, 0xf0,  // cmp rax,rsi
          0x72, 0xe8});      // jb top
  }

  void repeat_range(unsigned lo, unsigned hi) {
    emit({0x48, 0x39, 0xf0,  // cmp rax,rsi
          0x73, 0x17,        // jae exit
          0x44, 0x0f, 0xb6, 0x04,
          0x07,  // top: movzx r8d,byte [rdi+rax]
          0x41, 0x80, 0xe8, static_cast<unsigned char>(lo),       // sub r8b,lo
          0x41, 0x80, 0xf8, static_cast<unsigned char>(hi - lo),  // cmp r8b,span
          0x77, 0x08,                                             // ja exit
          0x48, 0xff, 0xc0,                                       // inc rax
          0x48, 0x39, 0xf0,                                       // cmp rax,rsi
          0x72, 0xe9});                                           // jb top
  }

  size_t range_mismatch(unsigned lo, unsigned hi) {
    emit({0x44, 0x8a, 0x04, 0x07,                            // mov r8b,[rdi+rax]
          0x41, 0x80, 0xe8, static_cast<unsigned char>(lo),  // sub r8b,lo
          0x41, 0x80, 0xf8, static_cast<unsigned char>(hi - lo),  // cmp r8b,span
          0x0f, 0x87, 0, 0, 0, 0});                               // ja mismatch
    return failed ? View::npos : size() - 4;
  }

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
    // A uniform disp32 keeps subsequent vector loops at the same
    // offsets for small and large capture banks.
    static_assert(2 * Names::compact * 8 <= 65536);
    auto offset = slot * 8;
    emit({0x48, 0x89, 0x81, static_cast<unsigned char>(offset),
          static_cast<unsigned char>(offset >> 8), 0, 0});
  }

  void finish(int result = -1) {
    if (!result) {
      emit({0x31, 0xc0});  // xor eax,eax
    } else if (result > 0) {
      emit({0xb8});
      word(result);
    }
    emit({0xc3});
  }
};

}  // namespace rexc::detail::x86

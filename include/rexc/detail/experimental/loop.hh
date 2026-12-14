#pragma once
#include <memory>

#include "../jit_kernel.hh"

namespace rexc::experimental::impl {

using namespace rexc::detail;

struct State {
  Bits raw;
  bool left = false, accept = false, ready = false;
  unsigned visits = 0;
  int next[256]{}, count = 0, last = -1;
  unsigned char member[256]{}, lut[32]{};
  Kernel native;

  size_t skip(View s) const {
    [[maybe_unused]] static constexpr unsigned char bits[16] = {
        1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    size_t i = 0;
    for (; i + 16 <= s.size(); i += 16) {
#if defined(REXC_DETAIL_NEON)
      auto v = vld1q_u8((const unsigned char*)s.data() + i);
      auto idx = vorrq_u8(vandq_u8(v, vdupq_n_u8(15)),
                          vandq_u8(vshrq_n_u8(v, 3), vdupq_n_u8(16)));
      auto ok = vtstq_u8(vqtbl2q_u8(vld1q_u8_x2(lut), idx),
                         vqtbl1q_u8(vld1q_u8(bits), vshrq_n_u8(v, 4)));
      auto mask = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(
                                    vreinterpretq_u16_u8(vmvnq_u8(ok)), 4)),
                                0);
      if (mask) return i + std::countr_zero(mask) / 4;
#elif defined(REXC_DETAIL_SSSE3)
      auto load = [](const void* p) {
        return _mm_loadu_si128((const __m128i*)p);
      };
      auto v = load(s.data() + i);
      auto m =
          _mm_or_si128(_mm_shuffle_epi8(load(lut), v),
                       _mm_shuffle_epi8(load(lut + 16),
                                        _mm_xor_si128(v, _mm_set1_epi8(-128))));
      auto b = _mm_shuffle_epi8(
          load(bits), _mm_and_si128(_mm_srli_epi16(v, 4), _mm_set1_epi8(15)));
      unsigned mask = _mm_movemask_epi8(
          _mm_cmpeq_epi8(_mm_and_si128(m, b), _mm_setzero_si128()));
      if (mask) return i + std::countr_zero(mask);
#else
      break;
#endif
    }
    while (i < s.size() && member[(unsigned char)s[i]]) ++i;
    return i;
  }
};

struct Lazy {
  Compiler c;
  std::vector<std::unique_ptr<State>> states;

  int intern(Bits raw, bool left) {
    for (size_t i = 1; i < states.size(); ++i)
      if (states[i]->raw == raw && states[i]->left == left) return int(i);
    c.check(states.size() < 512, "state limit");
    auto& s = *states.emplace_back(std::make_unique<State>());
    s.raw = raw;
    s.left = left;
    return int(states.size() - 1);
  }

  explicit Lazy(View pattern) : c{pattern} {
    c.tree.push_back({Op::empty});
    c.p.code.push_back({Op::accept});
    int root = c.expression();
    c.check(c.pos == pattern.size(), "unexpected )");
    Bits first;
    first.set(c.lower(root, 0));
    intern(first, false);
  }

  void expand(int id, State& s) {
    Bits active, cross, final;
    Compiler::for_each(s.raw, [&](int pc) {
      c.close(active, pc, !id, false, false);
      if (c.has_boundary) c.close(cross, pc, !id, false, true);
      c.close(final, pc, !id, true, s.left);
    });
    s.accept = final.has(0);
    for (int b = 0; b < 256; ++b) {
      Bits dest;
      bool right = c.has_boundary && rexc::detail::word(b);
      Compiler::for_each(s.left != right ? cross : active, [&](int pc) {
        auto n = c.p.code[pc];
        if (n.op == Op::byte && c.p.sets[n.a].has(b)) dest.set(n.b);
      });
      if ((s.next[b] = intern(dest, right)) == id) {
        s.member[b] = 1;
        s.lut[(b & 15) + (b >> 7) * 16] |= 1 << ((b >> 4) & 7);
        ++s.count;
        s.last = b;
      }
    }
    s.ready = true;
  }

  enum Mode { scalar, simd, jit };

  bool test(View v, Mode mode) {
    int id = 0;
    for (;;) {
      auto& s = *states[id];
      if (!s.ready) expand(id, s);
      if (v.empty() || s.count == 256) return s.accept;
      if (s.count && mode != scalar && s.member[(unsigned char)v.front()]) {
        if (mode == jit && s.visits < 8 && ++s.visits == 8)
          s.native.loop(s.count == 1 ? s.last : -1);
        size_t n =
            mode == jit && s.native.image ? s.native(v, s.member) : s.skip(v);
        if (n == v.size()) return s.accept;
        v.remove_prefix(n);
      }
      id = s.next[(unsigned char)v.front()];
      v.remove_prefix(1);
    }
  }
};

}  // namespace rexc::experimental::impl

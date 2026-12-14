#pragma once
#include <cstring>
#include <memory>

#include "rexc.hh"

#if !defined(REXC_DISABLE_JIT) && (defined(__APPLE__) || defined(__linux__)) && \
    !defined(__ILP32__) && !defined(__wasm__) &&                                \
    (defined(__x86_64__) ||                                                     \
     (defined(__aarch64__) && defined(__AARCH64EL__) && !defined(__arm64e__)))
#define REXC_RESEARCH_NATIVE
#endif

namespace rexc::experimental::impl {

using namespace rexc::detail;

// Private, bounded emitter for the experiments. The only input-dependent
// operands are table offsets, byte constants and validated tag slots.
struct Kernel {
  using Fn = size_t (*)(const char*, size_t, const unsigned char*, size_t*);
  std::vector<unsigned char> code;
  void* image = nullptr;
  Kernel() = default;
  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;

  ~Kernel() {
#ifdef REXC_RESEARCH_NATIVE
    if (image) pages::recycle(image, code.size());
#endif
  }

  void emit(std::initializer_list<unsigned char> x) {
    code.insert(code.end(), x);
  }

  void word(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) code.push_back((v >> (8 * i)) & 255);
  }

  void begin() {
#if defined(__aarch64__)
    word(0xd2800004);  // mov x4,#0
#else
    emit({0x31, 0xc0});  // xor eax,eax
#endif
  }

  enum Condition { equal, different, exhausted };

  size_t branch(Condition c) {
#if defined(__aarch64__)
    word(0x54000000u + unsigned(c));
#else
    emit({0x0f, static_cast<unsigned char>(c == equal       ? 0x84
                                           : c == different ? 0x85
                                                            : 0x83)});
    word(0);
#endif
    return code.size() - 4;
  }

  void patch(size_t at, size_t target) {
    auto delta = std::int32_t(target) - std::int32_t(at);
#if defined(__aarch64__)
    std::uint32_t v = 0;
    std::memcpy(&v, code.data() + at, 4);
    v |= ((std::uint32_t(delta / 4) & 0x7ffff) << 5);
#else
    auto v = std::uint32_t(delta - 4);
#endif
    std::memcpy(code.data() + at, &v, 4);
  }

  size_t end_check() {
#if defined(__aarch64__)
    word(0xeb01009f);
#else
    emit({0x48, 0x39, 0xf0});
#endif
    return branch(exhausted);
  }

  void increment() {
#if defined(__aarch64__)
    word(0x91000484);
#else
    emit({0x48, 0xff, 0xc0});
#endif
  }

  // Returns the branch condition that means 'not a member'.
  Condition predicate(unsigned table, int literal = -1) {
    if (table >= 16 || literal > 255) throw rexc::Error{0, "native table limit"};
#if defined(__aarch64__)
    word(0x38646805);  // ldrb w5,[x0,x4]
    if (literal < 0) {
      word(0x8b050045);  // add x5,x2,x5
      word(0x394000a5 | (table << 18));
    }
    word(0x710000bf | (unsigned(std::max(literal, 0)) << 10));
#else
    if (literal < 0) {
      emit({0x44, 0x0f, 0xb6, 0x04, 0x07, 0x42, 0x80, 0xbc, 0x02});
      word(table * 256);
      emit({0});
    } else
      emit({0x80, 0x3c, 0x07, static_cast<unsigned char>(literal)});
#endif
    return literal < 0 ? equal : different;
  }

  void save(unsigned slot) {
    if (slot >= 66) throw rexc::Error{0, "native tag limit"};
#if defined(__aarch64__)
    word(0xf9000064 | (slot << 10));
#else
    emit({0x48, 0x89, 0x81});
    word(slot * 8);
#endif
  }

  void finish(int result = -1) {
#if defined(__aarch64__)
    word(result < 0 ? 0xaa0403e0 : result ? 0xd2800020 : 0xd2800000);
    word(0xd65f03c0);
#else
    if (result >= 0) {
      emit({0xb8});
      word(result);
    }
    emit({0xc3});
#endif
  }

  bool publish() {
#ifdef REXC_RESEARCH_NATIVE
    if (image || code.empty() || code.size() > pages::mapping_size) return false;
    auto [mem, dirty] = pages::acquire();
    if (!mem) return false;
    std::memcpy(mem, code.data(), code.size());
    auto size = std::max(dirty, code.size());
    for (auto i = code.size(); i < size;) {
#if defined(__aarch64__)
      std::uint32_t trap = 0xd4200000;
      std::memcpy(static_cast<char*>(mem) + i, &trap, 4);
      i += 4;
#else
      static_cast<unsigned char*>(mem)[i++] = 0xcc;
#endif
    }
    if (mprotect(mem, pages::mapping_size, PROT_READ | PROT_EXEC)) {
      munmap(mem, pages::mapping_size);
      return false;
    }
    __builtin___clear_cache(static_cast<char*>(mem),
                            static_cast<char*>(mem) + size);
    image = mem;
    return true;
#else
    return false;
#endif
  }

  size_t operator()(View s, const unsigned char* table,
                    size_t* tags = nullptr) const {
    return reinterpret_cast<Fn>(image)(s.data(), s.size(), table, tags);
  }

  bool loop(int singleton) {
    begin();
    auto empty = end_check();
    auto entry = code.size();
    auto stop = branch(predicate(0, singleton));
    increment();
    auto done = end_check();
    auto again = branch(different);
    patch(again, entry);
    for (auto b : {empty, stop, done}) patch(b, code.size());
    finish();
    return publish();
  }
};

}  // namespace rexc::experimental::impl

namespace rexc::experimental::impl {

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
#if (defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
     !defined(REXC_DISABLE_SIMD))
      auto v = vld1q_u8((const unsigned char*)s.data() + i);
      auto idx = vorrq_u8(vandq_u8(v, vdupq_n_u8(15)),
                          vandq_u8(vshrq_n_u8(v, 3), vdupq_n_u8(16)));
      auto ok = vtstq_u8(vqtbl2q_u8(vld1q_u8_x2(lut), idx),
                         vqtbl1q_u8(vld1q_u8(bits), vshrq_n_u8(v, 4)));
      auto mask = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(
                                    vreinterpretq_u16_u8(vmvnq_u8(ok)), 4)),
                                0);
      if (mask) return i + std::countr_zero(mask) / 4;
#elif (defined(__SSSE3__) && !defined(REXC_DISABLE_SIMD))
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

// Deterministic tagged chains. Each variable-length loop must have a
// disjoint exit. Tags are written directly at the transition boundary.
struct Tagged {
  Kernel k;
  unsigned char tables[4096]{};
  size_t tags[66]{};

  bool build(const Program& p) {
    Sequence plan(p);
    if (!plan.valid || plan.end_run.length || p.sets.size() > 16) return false;
    for (size_t t = 0; t < p.sets.size(); ++t)
      for (int b = 0; b < 256; ++b) tables[256 * t + b] = p.sets[t].has(b);
    std::vector<size_t> failures;
    k.begin();
    k.save(0);
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::save) {
        k.save(n.a);
        continue;
      }
      bool loop = n.op == Op::alt;
      if (loop) {
        n = p.code[n.a];
        if (n.b != pc) return false;
      }
      if (n.op != Op::byte) return false;
      Interval set(p.sets[n.a]);
      auto empty = k.end_check();
      auto top = k.code.size();
      auto mismatch = k.branch(k.predicate(n.a, set.lo == set.hi ? set.lo : -1));
      k.increment();
      if (loop) {
        auto end = k.end_check();
        auto jump = k.branch(Kernel::different);
        k.patch(jump, top);
        for (auto i : {empty, end, mismatch}) k.patch(i, k.code.size());
      } else {
        failures.push_back(empty);
        failures.push_back(mismatch);
      }
    }
    auto complete = k.end_check();
    for (auto offset : failures) k.patch(offset, k.code.size());
    k.finish(0);
    k.patch(complete, k.code.size());
    k.save(1);
    k.finish(1);
    return k.publish();
  }

  bool match(View s) { return k(s, tables, tags); }
};
#if (defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
     !defined(REXC_DISABLE_SIMD)) ||                                          \
    (defined(__SSSE3__) && !defined(REXC_DISABLE_SIMD))
using Byte = unsigned char;
#if (defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
     !defined(REXC_DISABLE_SIMD))
using V = uint8x16_t;

inline V load(const Byte* p) { return vld1q_u8(p); }

inline V select16(V table, V index) { return vqtbl1q_u8(table, index); }

inline V low(V b) { return vandq_u8(b, vdupq_n_u8(15)); }

inline V high(V b) { return vshrq_n_u8(b, 4); }

inline bool any(V b) { return vmaxvq_u8(b); }
#else
using V = __m128i;

inline V load(const Byte* p) { return _mm_loadu_si128((const V*)p); }

inline V select16(V table, V index) { return _mm_shuffle_epi8(table, index); }

inline V low(V b) { return _mm_and_si128(b, _mm_set1_epi8(15)); }

inline V high(V b) { return low(_mm_srli_epi16(b, 4)); }

inline bool any(V b) {
  return _mm_movemask_epi8(_mm_cmpeq_epi8(b, _mm_setzero_si128())) != 65535;
}
#endif
struct Parallel {
  V transition[256];
  bool accept[16]{};

  explicit Parallel(const Program& p) {
    if (p.rows.size() > 16) throw rexc::Error{0, "needs <=16 states"};
    for (int b = 0; b < 256; ++b) {
      Byte lanes[16]{};
      for (size_t i = 0; i < p.rows.size(); ++i) {
        lanes[i] = p.edges[i * p.width + p.classes[b]];
        accept[i] = p.rows[i].accept;
      }
      transition[b] = load(lanes);
    }
  }

  bool test(View s) const {
    auto p = (const Byte*)s.data();
    size_t i = 0;
    int state = 0;
    // Each chunk evaluates all possible entry states. Compose the four
    // maps in source order so no prediction or replay is required.
    for (; i + 128 <= s.size(); i += 128) {
      V a = transition[p[i]], b = transition[p[i + 32]],
        c = transition[p[i + 64]], d = transition[p[i + 96]];
      for (int j = 1; j < 32; ++j) {
        a = select16(transition[p[i + j]], a);
        b = select16(transition[p[i + j + 32]], b);
        c = select16(transition[p[i + j + 64]], c);
        d = select16(transition[p[i + j + 96]], d);
      }
      V map = select16(select16(d, c), select16(b, a));
      state = ((const Byte*)&map)[state];
    }
    for (; i < s.size(); ++i) state = ((const Byte*)&transition[p[i]])[state];
    return accept[state];
  }
};

struct Fat {
  std::vector<std::string> words;
  std::vector<unsigned> bucket[16], initial[256];
  Byte lut[2][3][2][16]{};

  explicit Fat(std::vector<std::string> dict) : words(std::move(dict)) {
    if (words.size() > 1000) throw rexc::Error{0, "dictionary too large"};
    for (unsigned i = 0; i < words.size(); ++i) {
      auto& w = words[i];
      if (w.size() < 3) throw rexc::Error{i, "need three bytes"};
      int id = i % 16;
      initial[(Byte)w[0]].push_back(i);
      bucket[id].push_back(i);
      for (int j = 0; j < 3; ++j) {
        lut[id / 8][j][0][w[j] & 15] |= 1 << (id % 8);
        lut[id / 8][j][1][(Byte)w[j] >> 4] |= 1 << (id % 8);
      }
    }
  }

  size_t scalar(View s, size_t pos = 0) const {
    for (; pos < s.size(); ++pos)
      for (auto i : initial[(Byte)s[pos]])
        if (s.substr(pos).starts_with(words[i])) return pos;
    return View::npos;
  }

  size_t find(View s, bool adaptive = true) const {
    int dense = 0;
    size_t pos = 0;
    for (; pos + 18 <= s.size(); pos += 16) {
      V a{}, b{};
      for (int j = 0; j < 3; ++j) {
        auto v = load((const Byte*)s.data() + pos + j);
        auto filter = [&](int half) {
          auto& t = lut[half][j];
          return select16(load(t[0]), low(v)) & select16(load(t[1]), high(v));
        };
        a = j ? a & filter(0) : filter(0);
        b = j ? b & filter(1) : filter(1);
      }
      if (!any(a | b)) {
        dense = 0;
        continue;
      }
      // Repeated nonempty blocks signal saturation. Switch just once.
      if (adaptive && (++dense >= 3 || (words.size() >= 256 && any(a & b))))
        return scalar(s, pos);
      for (int j = 0; j < 16; ++j) {
        unsigned mask = ((const Byte*)&a)[j] + 256 * ((const Byte*)&b)[j];
        for (; mask; mask &= mask - 1)
          for (auto i : bucket[std::countr_zero(mask)])
            if (s.substr(pos + j).starts_with(words[i])) return pos + j;
      }
    }
    return scalar(s, pos);
  }
};
#endif

}  // namespace rexc::experimental::impl

#undef REXC_RESEARCH_NATIVE

namespace rexc::experimental {

// Per-worker full-match cache. Only the benchmark enables hot codegen.
class LoopDfa {
  impl::Lazy cache;

 public:
  explicit LoopDfa(std::string_view pattern) : cache(pattern) {}

  bool test(std::string_view text) { return cache.test(text, impl::Lazy::simd); }
};

// Only deterministic tagged chains are supported. Construction fails
// before use if a chain cannot be compiled or native pages are unavailable.
class TaggedDfa {
  impl::Tagged code;
  std::size_t slots;

 public:
  explicit TaggedDfa(std::string_view pattern) {
    auto p = detail::Compiler{pattern}.build();
    slots = p.names.size();
    if (!code.build(p))
      throw Error{0, "unsupported tagged chain or native code unavailable"};
  }

  using Groups = std::array<std::optional<std::string_view>, 9>;

  std::optional<Groups> match(std::string_view text) {
    if (!code.match(text)) return {};
    Groups result{};
    for (std::size_t i = 0; i < slots; ++i)
      result[i] =
          text.substr(code.tags[i * 2], code.tags[i * 2 + 1] - code.tags[i * 2]);
    return result;
  }
};
#if (defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
     !defined(REXC_DISABLE_SIMD)) ||                                          \
    (defined(__SSSE3__) && !defined(REXC_DISABLE_SIMD))
class ChunkDfa {
  impl::Parallel dfa;

 public:
  explicit ChunkDfa(std::string_view pattern)
      : dfa(detail::Compiler{pattern}.build()) {}

  bool test(std::string_view text) const { return dfa.test(text); }
};

class Dictionary {
  impl::Fat filter;

 public:
  explicit Dictionary(std::vector<std::string> words)
      : filter(std::move(words)) {}

  std::size_t find(std::string_view text) const { return filter.find(text); }
};
#endif

}  // namespace rexc::experimental

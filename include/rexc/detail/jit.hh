#pragma once
#include <algorithm>
#include <atomic>

#include "direct.hh"

#if !defined(REXC_DISABLE_JIT) && (defined(__APPLE__) || defined(__linux__)) && \
    !defined(__ILP32__) && !defined(__wasm__)
#if defined(__x86_64__)
#include "x86.hh"
#define REXC_NATIVE_DFA
#elif defined(__aarch64__) && defined(__AARCH64EL__) && !defined(__arm64e__)
#define REXC_NATIVE_DFA
#endif
#endif
#ifdef REXC_NATIVE_DFA
#include <sys/mman.h>
#endif

namespace rexc::detail {

#ifdef REXC_NATIVE_DFA
namespace pages {

constexpr size_t mapping_size = 16384;

// One idle RX mapping per process. A writer takes exclusive ownership before
// switching to RW. A live regex never shares its page with another writer.
// Keep the old code size and mapping together. Never wait on another
// compiler or hold the guard while asking the OS to change permissions.
struct Page {
  void* address = nullptr;
  size_t dirty = mapping_size;
};

inline constinit Page idle;
inline constinit std::atomic_flag busy{};

inline Page acquire() {
  if (!busy.test_and_set(std::memory_order_acquire)) {
    auto page = idle;
    idle = {};
    busy.clear(std::memory_order_release);
    if (page.address) {
      if (mprotect(page.address, mapping_size, PROT_READ | PROT_WRITE) == 0)
        return page;
      munmap(page.address, mapping_size);
    }
  }
  void* mem = mmap(nullptr, mapping_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  return {mem == MAP_FAILED ? nullptr : mem, mapping_size};
}

inline void recycle(void* mem, size_t bytes) {
  if (!busy.test_and_set(std::memory_order_acquire)) {
    bool available = !idle.address;
    if (available) idle = {mem, bytes};
    busy.clear(std::memory_order_release);
    if (available) return;
  }
  munmap(mem, mapping_size);
}

}  // namespace pages
#if defined(__aarch64__)
namespace arm64 {

using Word = std::uint32_t;
constexpr size_t capacity = pages::mapping_size / sizeof(Word);
// Templates use x0 for the input, x1 for its length and x2/x3 as scratch.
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

struct Emitter {
  struct Patch {
    std::uint16_t at, target;
  };

  Word* dst;
  size_t used = 0, count = 0;
  std::uint16_t labels[514];
  Patch patches[capacity];

  explicit Emitter(void* mem) : dst(static_cast<Word*>(mem)) {}

  void put(Word w) {
    if (used < capacity) dst[used++] = w;
  }

  template <size_t N>
  void block(const Word (&words)[N]) {
    for (auto w : words) put(w);
  }

  void branch(Word opcode, size_t target) {
    if (used >= capacity) return;
    patches[count++] = {static_cast<std::uint16_t>(used),
                        static_cast<std::uint16_t>(target)};
    put(opcode);
  }

  size_t finish(size_t done) {
    labels[done + 1] = used;
    block(success);
    labels[done] = used;
    block(failure);
    if (used >= capacity) return 0;
    for (size_t i = 0; i < count; ++i) {
      auto [at, target] = patches[i];
      auto delta = Word(labels[target]) - Word(at);
      dst[at] |=
          dst[at] == jump ? (delta & 0x3ffffff) : ((delta & 0x7ffff) << 5);
    }
    return used * sizeof(Word);
  }

  // LDUR permits unaligned loads. The full-length guard dominates every
  // access, and the last chunk is never rounded up to a wider load.
  void literal(const Direct& plan, unsigned pos, unsigned width) {
    if (pos > 255) {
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
    put(step[0]);
    if (lo) put(range_check[1] | (Word(lo) << 10));
    put(range_check[2] | (Word(high - lo) << 10));
    branch(hi, 1);
    put(0xf1000421);  // subs x1,x1,#1
    branch(ne, 0);
    return finish(1);
  }

  size_t fixed(const Direct& plan) {
    if (plan.run) return repeated(plan);
    put(length_check[0] | (Word(plan.length) << 10));
    branch(length_check[1], 0);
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
    if (done > 512) return 0;
    unsigned ends[256];
    for (unsigned c = 0; c < 255; ++c)
      if (p.classes[c] != p.classes[c + 1]) ends[p.classes[c]] = c;
    for (size_t i = 0; i < done; ++i) {
      if (used >= capacity) return 0;
      labels[i] = used;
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

}  // namespace arm64
#endif
#endif

enum class JitStatus {
  disabled,
  unsupported,
  allocation_failed,
  emission_failed,
  protection_failed,
  ready
};

class Native {
 public:
  using Function = bool (*)(const char*, size_t);
  Native() = default;
  Native(const Native&) = delete;
  Native& operator=(const Native&) = delete;

  Function get() const { return reinterpret_cast<Function>(image); }

  size_t size() const { return bytes; }

  JitStatus status() const { return state; }

  ~Native() { reset(); }

  void reset() {
#ifdef REXC_NATIVE_DFA
    if (image) pages::recycle(image, bytes);
#endif
    image = nullptr;
    bytes = 0;
    state = JitStatus::disabled;
  }

  void build([[maybe_unused]] const Program& p,
             [[maybe_unused]] const Direct& plan) {
    reset();
    state = JitStatus::unsupported;
#ifdef REXC_NATIVE_DFA
    auto [mem, dirty] = pages::acquire();
    if (!mem) {
      state = JitStatus::allocation_failed;
      return;
    }
#if defined(__x86_64__)
    x86::Emitter writer(mem, pages::mapping_size);
#else
    arm64::Emitter writer(mem);
#endif
    size_t n = plan.active ? writer.fixed(plan) : writer.dfa(p);
    if (!n) {
      state = JitStatus::emission_failed;
      munmap(mem, pages::mapping_size);
      return;
    }
    // A new page needs a full trap tail. Reused bytes beyond the previous
    // code are already traps. Only overwrite and flush the changed prefix.
    size_t changed = std::max(n, dirty);
#if defined(__x86_64__)
    std::fill_n(static_cast<unsigned char*>(mem) + n, changed - n,
                0xcc);  // int3
#else
    std::fill(static_cast<arm64::Word*>(mem) + n / sizeof(arm64::Word),
              static_cast<arm64::Word*>(mem) + changed / sizeof(arm64::Word),
              0xd4200000u);  // brk #0
#endif
    if (mprotect(mem, pages::mapping_size, PROT_READ | PROT_EXEC) != 0) {
      state = JitStatus::protection_failed;
      munmap(mem, pages::mapping_size);
      return;
    }
    __builtin___clear_cache(static_cast<char*>(mem),
                            static_cast<char*>(mem) + changed);
    image = mem;
    bytes = n;
    state = JitStatus::ready;
#endif
  }

 private:
  JitStatus state = JitStatus::disabled;
  void* image = nullptr;
  size_t bytes = 0;
};

}  // namespace rexc::detail

#undef REXC_NATIVE_DFA

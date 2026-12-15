#pragma once
#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <type_traits>

#include "../engine/direct.hh"

#if !defined(REXC_DISABLE_JIT) && (defined(__APPLE__) || defined(__linux__)) && \
    !defined(__ILP32__) && !defined(__wasm__)
#if defined(__x86_64__)
#include "jit_x86.hh"
#define REXC_NATIVE_EMITTER x86::Emitter
#elif defined(__aarch64__) && defined(__AARCH64EL__) && !defined(__arm64e__)
#include "jit_arm64.hh"
#define REXC_NATIVE_EMITTER arm64::Emitter
#endif
#endif
#ifdef REXC_NATIVE_EMITTER
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__aarch64__) && defined(MAP_JIT) && \
    !defined(REXC_DISABLE_MAP_JIT)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <pthread.h>
#define REXC_APPLE_JIT
#endif
#endif
#define REXC_DETAIL_NATIVE
#endif

namespace rexc::detail {

#ifdef REXC_NATIVE_EMITTER
namespace pages {

// Reserve address space once. Slots remain exclusively owned until the
// last copy of a compiled expression releases its image.
constexpr size_t mapping_size = 16384;  // maximum individual image
constexpr size_t slab_size = 16 * 1024 * 1024;
constexpr size_t quantum = 64;

struct Slab {
  std::atomic_flag busy{};
  unsigned char* base = nullptr;
  size_t unit = 0;
  bool per_thread = false;
  std::uint64_t occupied[slab_size / quantum / 64]{};
  size_t hint = 0;

  struct Guard {
    std::atomic_flag& flag;

    explicit Guard(std::atomic_flag& f) : flag(f) {
      while (flag.test_and_set(std::memory_order_acquire)) {
      }
    }

    ~Guard() { flag.clear(std::memory_order_release); }
  };

  bool open() {
    int flags = MAP_PRIVATE | MAP_ANON;
    int protection = PROT_NONE;
#if defined(REXC_APPLE_JIT)
    if (__builtin_available(macOS 11.0, *)) {
      if (pthread_jit_write_protect_supported_np()) {
        per_thread = true;
        flags |= MAP_JIT;
        protection = PROT_READ | PROT_WRITE | PROT_EXEC;
      }
    }
#endif
    auto page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || page % quantum || slab_size % size_t(page)) return false;
    unit = per_thread ? quantum : size_t(page);
    auto mem = mmap(nullptr, slab_size, protection, flags, -1, 0);
    if (mem == MAP_FAILED) return false;
    base = static_cast<unsigned char*>(mem);
    return true;
  }

  size_t rounded(size_t bytes) const { return (bytes + unit - 1) / unit * unit; }

  unsigned char* acquire(size_t bytes) {
    Guard lock(busy);
    if (!base && !open()) return nullptr;
    const auto count = rounded(bytes) / unit, end = slab_size / unit;
    // Next fit with wraparound. Never span the end of the mapping.
    size_t run = 0;
    for (size_t k = 0; k < end + count - 1; ++k) {
      auto i = (hint + k) % end;
      if (!i) run = 0;
      if (occupied[i / 64] & (std::uint64_t{1} << (i % 64))) {
        run = 0;
        continue;
      }
      if (++run == count) {
        auto first = i + 1 - count;
        for (auto j = first; j <= i; ++j)
          occupied[j / 64] |= std::uint64_t{1} << (j % 64);
        hint = (i + 1) % end;
        return base + first * unit;
      }
    }
    return nullptr;
  }

  void recycle(void* ptr, size_t bytes) {
    Guard lock(busy);
    auto first = size_t(static_cast<unsigned char*>(ptr) - base) / unit;
    for (auto i = first; i < first + rounded(bytes) / unit; ++i)
      occupied[i / 64] &= ~(std::uint64_t{1} << (i % 64));
    hint = first;
  }
};

inline constinit Slab slab;

inline void recycle(void* ptr, size_t bytes) { slab.recycle(ptr, bytes); }

// Under page protection the allocation unit is one or more complete OS
// pages. MAP_JIT permits smaller independent slots on Apple silicon.
inline void* publish(const void* code, size_t bytes, bool& protection_failed) {
  if (!bytes || bytes > mapping_size) return nullptr;
  constexpr auto trap = REXC_NATIVE_EMITTER<mapping_size>::trap;
  using Unit = std::remove_const_t<decltype(trap)>;
  if (bytes % sizeof(Unit)) return nullptr;
  auto* dst = slab.acquire(bytes);
  if (!dst) return nullptr;
  auto length = slab.rounded(bytes);
  auto fail = [&]() -> void* {
    protection_failed = true;
    recycle(dst, bytes);
    return nullptr;
  };
  if (!slab.per_thread && mprotect(dst, length, PROT_READ | PROT_WRITE))
    return fail();
#if defined(REXC_APPLE_JIT)
  if (__builtin_available(macOS 11.0, *)) {
    if (slab.per_thread) pthread_jit_write_protect_np(0);
  }
#endif
  std::memcpy(dst, code, bytes);
  std::fill(reinterpret_cast<Unit*>(dst + bytes),
            reinterpret_cast<Unit*>(dst + length), trap);
#if defined(REXC_APPLE_JIT)
  if (__builtin_available(macOS 11.0, *)) {
    if (slab.per_thread) pthread_jit_write_protect_np(1);
  }
#endif
  if (!slab.per_thread && mprotect(dst, length, PROT_READ | PROT_EXEC))
    return fail();
  __builtin___clear_cache(reinterpret_cast<char*>(dst),
                          reinterpret_cast<char*>(dst + length));
  return dst;
}

}  // namespace pages

#undef REXC_APPLE_JIT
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
#ifdef REXC_NATIVE_EMITTER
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
    if (!plan.active && p.rows.empty()) return;
#ifdef REXC_NATIVE_EMITTER
    if (plan.active) {
      Workspace<2048> small;
      emit(small, p, plan);
    } else {
      using Buffer = Workspace<pages::mapping_size>;
      std::unique_ptr<Buffer> large(new (std::nothrow) Buffer);
      if (!large) {
        state = JitStatus::allocation_failed;
        return;
      }
      emit(*large, p, plan);
    }
#endif
  }

 private:
#ifdef REXC_NATIVE_EMITTER
  template <size_t N>
  struct Workspace {
    alignas(16) unsigned char code[N]{};
    REXC_NATIVE_EMITTER<N> writer;

    Workspace() : writer(code) {}
  };

  template <size_t N>
  void emit(Workspace<N>& scratch, const Program& p, const Direct& plan) {
    auto& writer = scratch.writer;
    auto size = plan.active ? writer.fixed(plan) : writer.dfa(p);
    if (!size) {
      state = JitStatus::emission_failed;
      return;
    }
    bool failed = false;
    image = pages::publish(scratch.code, size, failed);
    if (!image) {
      state =
          failed ? JitStatus::protection_failed : JitStatus::allocation_failed;
      return;
    }
    bytes = size;
    state = JitStatus::ready;
  }
#endif
  JitStatus state = JitStatus::disabled;
  void* image = nullptr;
  size_t bytes = 0;
};

}  // namespace rexc::detail

#undef REXC_NATIVE_EMITTER

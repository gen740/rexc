#pragma once
#include <algorithm>
#include <atomic>
#include <type_traits>

#include "direct.hh"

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
#define REXC_DETAIL_NATIVE
#endif

namespace rexc::detail {

#ifdef REXC_NATIVE_EMITTER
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

// Reused bytes beyond the previous code are already traps. Only overwrite
// and flush the changed prefix. Both emitters produce whole instructions.
inline bool seal(void* mem, size_t bytes, size_t dirty) {
  constexpr auto trap = REXC_NATIVE_EMITTER<mapping_size>::trap;
  using Unit = std::remove_const_t<decltype(trap)>;
  auto* dst = static_cast<Unit*>(mem);
  size_t changed = std::max(bytes, dirty);
  std::fill(dst + bytes / sizeof(Unit), dst + changed / sizeof(Unit), trap);
  if (mprotect(mem, mapping_size, PROT_READ | PROT_EXEC) != 0) {
    munmap(mem, mapping_size);
    return false;
  }
  __builtin___clear_cache(static_cast<char*>(mem),
                          static_cast<char*>(mem) + changed);
  return true;
}

}  // namespace pages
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
#ifdef REXC_NATIVE_EMITTER
    auto [mem, dirty] = pages::acquire();
    if (!mem) {
      state = JitStatus::allocation_failed;
      return;
    }
    REXC_NATIVE_EMITTER<pages::mapping_size> writer(mem);
    size_t n = plan.active ? writer.fixed(plan) : writer.dfa(p);
    if (!n) {
      state = JitStatus::emission_failed;
      munmap(mem, pages::mapping_size);
      return;
    }
    if (!pages::seal(mem, n, dirty)) {
      state = JitStatus::protection_failed;
      return;
    }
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

#undef REXC_NATIVE_EMITTER

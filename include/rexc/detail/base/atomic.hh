#pragma once
#include "util.hh"

namespace rexc::base {

constexpr int relaxed = __ATOMIC_RELAXED, acquire = __ATOMIC_ACQUIRE,
              release = __ATOMIC_RELEASE;

template <class T>
class Atomic {
  T data;

 public:
  constexpr Atomic(T initial = {}) : data(initial) {}

  Atomic(const Atomic&) = delete;
  Atomic& operator=(const Atomic&) = delete;

  T load(int order = __ATOMIC_SEQ_CST) const {
    return __atomic_load_n(&data, order);
  }

  void store(T v, int order = __ATOMIC_SEQ_CST) {
    __atomic_store_n(&data, v, order);
  }

  void fetch_add(T n) { __atomic_fetch_add(&data, n, __ATOMIC_RELAXED); }

  bool compare_exchange_strong(T& expected, T desired) {
    return __atomic_compare_exchange_n(&data, &expected, desired, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
};

struct Flag {
  bool locked = false;

  bool test(int order) const { return __atomic_load_n(&locked, order); }

  bool test_and_set(int order) {
    return __atomic_exchange_n(&locked, true, order);
  }

  void clear(int order) { __atomic_store_n(&locked, false, order); }
};

// The builder publishes immutable data before readers observe state 2.
// All callers have non-reentrant initializers.
class Once {
  Atomic<unsigned char> state;

 public:
  template <class F>
  void run(F build) {
    for (;;) {
      if (state.load(acquire) == 2) return;
      unsigned char empty = 0;
      if (state.compare_exchange_strong(empty, 1)) {
        struct Publish {
          Atomic<unsigned char>& state;
          unsigned char next = 0;

          ~Publish() { state.store(next, release); }
        } publish{state};

        build();
        publish.next = 2;
        return;
      }
      while (state.load(acquire) == 1) {
#if defined(__aarch64__)
        asm volatile("yield");
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#endif
      }
    }
  }
};

}  // namespace rexc::base

#pragma once
#include "jit.hh"

#if defined(__aarch64__)
#include "jit_arm64.hh"
#else
#include "jit_x86.hh"
#endif

namespace rexc::detail {

#if defined(__aarch64__)
using TargetCode = arm64::LoopEmitter;
#else
using TargetCode = x86::LoopEmitter;
#endif

// Bounded emitter for tagged scans and hot DFA cycles. The only input-dependent
// operands are table offsets, byte constants and validated tag slots.
struct Kernel : TargetCode {
  using Fn = size_t (*)(const char*, size_t, const unsigned char*, size_t*);
  void* image = nullptr;
  Kernel() = default;
  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;

  ~Kernel() {
#ifdef REXC_DETAIL_NATIVE
    if (image) pages::recycle(image, code.size());
#endif
  }

  bool publish() {
#ifdef REXC_DETAIL_NATIVE
    if (image || failed || furthest >= code.size() || code.empty() ||
        code.size() > pages::mapping_size)
      return false;
    bool failed = false;
    image = pages::publish(code.data(), code.size(), failed);
    return image != nullptr;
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
    repeat(entry);
    for (auto b : {empty, stop}) patch(b, code.size());
    finish();
    return publish();
  }
};

}  // namespace rexc::detail

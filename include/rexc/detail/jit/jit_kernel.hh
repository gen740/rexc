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
struct Kernel {
  using Fn = size_t (*)(const char*, size_t, const unsigned char*, size_t*);
  void* image = nullptr;
  size_t bytes = 0;
  Kernel() = default;
  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;

  ~Kernel() {
#ifdef REXC_DETAIL_NATIVE
    if (image) pages::recycle(image, bytes);
#endif
  }

  bool publish([[maybe_unused]] const TargetCode& code) {
#ifdef REXC_DETAIL_NATIVE
    if (image || code.failed || code.furthest >= code.size() ||
        code.size() > pages::mapping_size)
      return false;
    bool failed = false;
    image = pages::publish(code.data(), code.size(), failed);
    if (image) bytes = code.size();
    return image != nullptr;
#else
    return false;
#endif
  }

  size_t operator()(View s, const unsigned char* table,
                    size_t* tags = nullptr) const {
    return reinterpret_cast<Fn>(image)(s.data(), s.size(), table, tags);
  }
};

}  // namespace rexc::detail

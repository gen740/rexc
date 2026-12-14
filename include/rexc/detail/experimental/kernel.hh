#pragma once
#include "../jit.hh"

#if defined(__aarch64__)
#include "kernel_arm64.hh"
#else
#include "kernel_x86.hh"
#endif

namespace rexc::experimental::impl {

#if defined(__aarch64__)
using TargetCode = Arm64Code;
#else
using TargetCode = X86Code;
#endif

// Private, bounded emitter for the experiments. The only input-dependent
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
    if (image || code.empty() || code.size() > pages::mapping_size) return false;
    auto [mem, dirty] = pages::acquire();
    if (!mem) return false;
    std::memcpy(mem, code.data(), code.size());
    if (!pages::seal(mem, code.size(), dirty)) return false;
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

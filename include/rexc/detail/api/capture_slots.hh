#pragma once
#include <array>
#include <vector>

#include "../engine/run.hh"

namespace rexc::detail {

// Runtime matches own their slots unless the byte caller supplies a buffer.
// Slot zero is the whole match. Each slot uses two tags in the verifier.
struct CaptureSlots {
  std::array<Capture, inline_slots> small{};
  // Zero selects regular slots. A keyword hit sets its group index or
  // npos for an alternative without a capture.
  size_t single = 0;
  std::vector<Capture> large;
  // Assertion-free scans can replay captures on the winning interval.
  bool deferred = false;

  Capture* prepare(size_t count, std::vector<Capture>* reuse = nullptr) {
    if (count <= small.size()) return small.data();
    auto& slots = reuse ? *reuse : large;
    slots.assign(count, std::nullopt);
    return slots.data();
  }

  // Iterators own their slots. Invalidate the whole span to signal EOF
  // without clearing the other captures or releasing reusable storage.
  void finish() { (large.empty() ? small[0] : large[0]).reset(); }

  Capture alternative(size_t i) const {
    if (i && (i != single || i == View::npos)) return {};
    return small[0];
  }

  Capture slot(size_t i) const {
    if (!large.empty()) return large[i];
    return i < small.size() ? small[i] : Capture{};
  }
};

}  // namespace rexc::detail

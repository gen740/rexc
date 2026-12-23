#pragma once
#include "../core/closure.hh"
#include "../scan/entry.hh"
#include "run.hh"

namespace rexc::detail {

struct ThreadMachine : private OrderedClosure {
  using OrderedClosure::storage_words;

  // The same ordered closure works for byte and scalar alphabets. Capture
  // registers and assertion positions are always byte offsets in the input.
  template <bool Tagged = true, class Cursor>
  static constexpr void threads(const auto& p, View text, Mode mode, size_t pos,
                                Capture* out, auto& scratch, Cursor cursor,
                                const Entry* entry = nullptr) {
    size_t width = p.code.size(), stride = Tagged ? 2 * p.names.size() : 0;
    if (!width || width > program_limit || (Tagged && !stride) ||
        stride > 2 * Names::capacity)
      ::rexc::detail::invalid({0, "invalid large program"});
    size_t lanes = width;
    if constexpr (requires { p.lanes; }) lanes = p.lanes;
    auto required = storage_words(width, lanes, stride);
    if constexpr (requires { scratch.resize(required); }) {
      // Small worklists only need the generation and initial tags cleared.
      // Keep the stack buffer out of the large-program path.
      if (required <= inline_words && scratch.capacity() < required)
        return on_stack([&](size_t* data) {
          walk<Tagged>(p, text, mode, pos, out, data, cursor, entry, width,
                       stride, lanes, fail);
        });
      scratch.resize(required);
    } else if (scratch.size() < required) {
      ::rexc::detail::invalid({0, "insufficient thread storage"});
    }
    walk<Tagged>(p, text, mode, pos, out, scratch.data(), cursor, entry, width,
                 stride, lanes, fail);
  }

 private:
  [[noreturn]] static void fail(const char* reason) {
    ::rexc::detail::invalid({0, reason});
  }

  static constexpr size_t inline_words = 256;

  [[gnu::noinline]] static void on_stack(auto use) {
    size_t local[inline_words];
    use(local);
  }
};

}  // namespace rexc::detail

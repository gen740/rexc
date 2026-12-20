#pragma once
#include "../compiler/program.hh"

namespace rexc::detail {

// Long runs normally use the block scanners. When states change more
// frequently, use an expanded row with direct ASCII edges and compact
// non-ASCII columns. Only tagless whole matches can discard every save.
class FullRows {
  static constexpr unsigned cap = 32, accept = 254, reject = 255;
  // Rows are pre-scaled. Values below one stride are reserved for
  // missing and terminal edges and can be checked with one compare.
  static constexpr unsigned stride = 256;
  std::vector<std::uint16_t> steps;

 public:
  // Missing transitions resume on the same scalar in the ordinary DFA.
  // The caller holds its lease while reading or growing this table.
  [[gnu::noinline]] std::optional<bool> run(View s, size_t& resume,
                                            unsigned& row, int width,
                                            auto& table, size_t states,
                                            auto dest) {
    if (states > cap) return {};
    if (steps.size() != states * stride) {
      steps.resize(states * stride);
      for (size_t i = 1; i < states; ++i) {
        auto page = steps.data() + i * stride;
        for (int c = 0; c < width; ++c) {
          auto r = dest(i * width + c);
          page[128 + c] = r == -1   ? accept
                          : r == -2 ? reject
                                    : unsigned(r) * stride;
        }
        for (int c = 0; c < 128; ++c) page[c] = page[128 + table.narrow[c]];
      }
    }
    auto pos = resume;
    unsigned id = (row / width) * stride;
    const unsigned char* data = reinterpret_cast<const unsigned char*>(s.data());
    const auto* pages = steps.data();
    if constexpr (std::endian::native == std::endian::little) {
      if (table.wide_only && s.size() >= 4) {
        auto limit = s.size() - 3;
        while (pos < limit) {
          auto at = pos;
          auto next = pages[id + 128 + table.next_wide(s, pos)];
          if (next < stride) {
            pos = at;
            break;
          }
          id = next;
        }
      }
    }
    while (pos < s.size()) {
      auto at = pos;
      auto c = data[pos];
      unsigned next;
      if (c < 128) {
        ++pos;
        next = pages[id + c];
        if (next >= stride) {
          id = next;
          continue;
        }
      } else {
        next = pages[id + 128 + table.next(s, pos)];
      }
      if (next < stride) {
        if (next) return next == accept;
        row = id / stride * width;
        resume = at;
        steps.clear();
        return {};
      }
      id = next;
    }
    auto end = pages[id + 128];
    if (end == reject || end == accept) return end == accept;
    row = id / stride * width;
    resume = pos;
    steps.clear();
    return {};
  }
};

}  // namespace rexc::detail

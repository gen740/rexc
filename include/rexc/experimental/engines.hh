#pragma once
#include "../bytes.hh"
#include "../detail/base/storage.hh"
#include "../detail/experimental/loop.hh"
#include "../detail/experimental/parallel.hh"
#include "../detail/experimental/regex_set.hh"
#include "../detail/jit/tagged.hh"

namespace rexc::experimental {

// Per-worker full-match cache with SIMD self-loop skipping.
class LoopDfa {
  impl::Lazy cache;

 public:
  explicit LoopDfa(rexc::View pattern) : cache(pattern) {}

  bool test(rexc::View text) { return cache.test(text); }
};

// Only deterministic tagged chains are supported. Construction fails
// before use if a chain cannot be compiled or native pages are unavailable.
class TaggedDfa {
  detail::Tagged code;
  size_t slots;

 public:
  explicit TaggedDfa(rexc::View pattern) {
    auto p = detail::Compiler{pattern}.build();
    if (p.names.size() > Groups{}.size())
      detail::invalid({0, "TaggedDfa supports at most eight captures"});
    slots = p.names.size();
    if (!code.build(p))
      detail::invalid(
          {0, "unsupported tagged chain or native code unavailable"});
  }

  using Groups = base::Array<Capture, 9>;

  base::Option<Groups> match(rexc::View text) {
    size_t tags[detail::inline_tags]{};
    if (!code.match(text, tags)) return {};
    Groups result{};
    for (size_t i = 0; i < slots; ++i)
      result[i] = text.substr(tags[i * 2], tags[i * 2 + 1] - tags[i * 2]);
    return result;
  }
};
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3)
class ChunkDfa {
  impl::Parallel dfa;

 public:
  explicit ChunkDfa(rexc::View pattern)
      : dfa(detail::Compiler{pattern}.build()) {}

  bool test(rexc::View text) const { return dfa.test(text); }
};

class Dictionary {
  impl::Fat filter;

 public:
  explicit Dictionary(const auto& words)
      : filter([&]() {
          base::Vec<base::Text> owned;
          owned.reserve(base::size(words));
          for (const auto& word : words) owned.emplace_back(View(word));
          return owned;
        }()) {}

  size_t find(rexc::View text) const { return filter.find(text); }
};
#endif

}  // namespace rexc::experimental

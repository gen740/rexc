#pragma once
#include "../bytes.hh"
#include "../detail/experimental/loop.hh"
#include "../detail/experimental/parallel.hh"
#include "../detail/experimental/regex_set.hh"
#include "../detail/jit/tagged.hh"

namespace rexc::experimental {

// Per-worker full-match cache with SIMD self-loop skipping.
class LoopDfa {
  impl::Lazy cache;

 public:
  explicit LoopDfa(std::string_view pattern) : cache(pattern) {}

  bool test(std::string_view text) { return cache.test(text); }
};

// Only deterministic tagged chains are supported. Construction fails
// before use if a chain cannot be compiled or native pages are unavailable.
class TaggedDfa {
  detail::Tagged code;
  std::size_t slots;

 public:
  explicit TaggedDfa(std::string_view pattern) {
    auto p = detail::Compiler{pattern}.build();
    if (p.names.size() > Groups{}.size())
      throw Error{0, "TaggedDfa supports at most eight captures"};
    slots = p.names.size();
    if (!code.build(p))
      throw Error{0, "unsupported tagged chain or native code unavailable"};
  }

  using Groups = std::array<std::optional<std::string_view>, 9>;

  std::optional<Groups> match(std::string_view text) {
    std::size_t tags[detail::inline_tags]{};
    if (!code.match(text, tags)) return {};
    Groups result{};
    for (std::size_t i = 0; i < slots; ++i)
      result[i] = text.substr(tags[i * 2], tags[i * 2 + 1] - tags[i * 2]);
    return result;
  }
};
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3)
class ChunkDfa {
  impl::Parallel dfa;

 public:
  explicit ChunkDfa(std::string_view pattern)
      : dfa(detail::Compiler{pattern}.build()) {}

  bool test(std::string_view text) const { return dfa.test(text); }
};

class Dictionary {
  impl::Fat filter;

 public:
  explicit Dictionary(std::vector<std::string> words)
      : filter(std::move(words)) {}

  std::size_t find(std::string_view text) const { return filter.find(text); }
};
#endif

}  // namespace rexc::experimental

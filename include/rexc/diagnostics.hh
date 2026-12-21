#pragma once
#include <string>
#include <string_view>

#include "dynamic.hh"

namespace rexc::diagnostics {

// Descriptive labels, not a serialization format. These are the byte
// dispatcher's entry points, before any subject-dependent decisions.
struct BytePlan {
  std::string_view scan, filter, contains, find_all;
};

template <class M>
struct SearchTrace {
  M match;
  std::string path;
};

}  // namespace rexc::diagnostics

namespace rexc::detail {

struct Diagnostics {
  static std::size_t bytes(const bytes::Regex& re) { return re.code_size(); }

  static std::size_t bytes(const unicode::Regex& re) {
    return re.plan->byte_plan ? bytes(*re.plan->byte_plan) : 0;
  }

  static constexpr std::string_view name(ScanKind kind) {
    constexpr std::string_view labels[]{
        "general",         "plain",         "pair",       "triple",
        "frequent triple", "folded triple", "byte class", "counted",
        "optional run",    "run",           "choices",    "keyed",
        "ending",          "context",       "fixed tail", "masked",
        "fields",          "edge"};
    static_assert(std::size(labels) == size_t(ScanKind::edge) + 1);
    return labels[size_t(kind)];
  }

  static diagnostics::BytePlan plan(const bytes::Regex& re) {
    constexpr std::string_view probes[]{
        "simple",  "direct",  "sparse column", "separator",
        "branch",  "ordered", "dictionary",    "literal",
        "whole",   "chain",   "one pass",      "lines",
        "end run", "window",  "choice",        "general"};
    constexpr std::string_view starts[]{
        "normal",     "fixed boundary", "suffix",      "short pair",
        "dictionary", "short literal",  "short class", "short context",
        "short tail", "leading run",    "required",    "branch",
        "fixed",      "compact",        "whole"};
    static_assert(std::size(probes) == size_t(EntryPlan::Probe::general) + 1);
    static_assert(std::size(starts) == size_t(EntryPlan::RangeStart::whole) + 1);
    const auto& entry = re.data->routes;
    return {name(re.data->scan),
            entry.guard_heads()   ? "heads or witness"
            : entry.use_witness() ? "witness"
                                  : "none",
            probes[size_t(entry.probe)], starts[size_t(entry.range_start)]};
  }

  struct Recorder {
    std::string& path;

    void operator()(std::string_view label) const {
      if (!path.empty()) path += " -> ";
      path += label;
    }

    void operator()(ScanKind kind) const { (*this)(name(kind)); }
  };

  static bytes::Match search(const bytes::Regex& re, View text, size_t pos,
                             Recorder record) {
    return re.dispatch<bytes::Regex::Output::captures>(text, pos, nullptr,
                                                       record);
  }

  static unicode::Match search(const unicode::Regex& re, View text, size_t pos,
                               Recorder record) {
    unicode::Regex::Scratch scratch;
    return re.search_at(text, pos, scratch, record);
  }
};

}  // namespace rexc::detail

namespace rexc::diagnostics {

// Published machine code only. Hot loops may be compiled during a search.
inline std::size_t code_size(const bytes::Regex& re) {
  return detail::Diagnostics::bytes(re);
}

inline std::size_t code_size(const Regex& re) {
  return detail::Diagnostics::bytes(re);
}

inline BytePlan plan(const bytes::Regex& re) {
  return detail::Diagnostics::plan(re);
}

// Run one actual search. Only the diagnostic call constructs a string.
// As with search(), the returned views borrow text.
template <class R>
inline auto trace_search(const R& re, std::string_view text,
                         std::size_t pos = 0) {
  std::string path;
  auto match = detail::Diagnostics::search(re, text, pos, {path});
  return SearchTrace{std::move(match), std::move(path)};
}

}  // namespace rexc::diagnostics

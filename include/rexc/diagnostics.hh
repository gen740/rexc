#pragma once
#include "detail/base/storage.hh"
#include "dynamic.hh"

namespace rexc::diagnostics {

// Descriptive labels, not a serialization format. These are the byte
// dispatcher's entry points, before any subject-dependent decisions.
struct BytePlan {
  rexc::View scan, filter, contains, find_all;
};

template <class M>
struct SearchTrace {
  M match;
  base::Text path;
};

}  // namespace rexc::diagnostics

namespace rexc::detail {

struct Diagnostics {
  static size_t bytes(const bytes::Regex& re) { return re.code_size(); }

  static size_t bytes(const unicode::Regex& re) {
    return re.plan->byte_plan ? bytes(*re.plan->byte_plan) : 0;
  }

  static constexpr rexc::View name(ScanKind kind) {
    constexpr rexc::View labels[]{
        "general",         "plain",         "pair",       "triple",
        "frequent triple", "folded triple", "byte class", "counted",
        "optional run",    "run",           "choices",    "keyed",
        "ending",          "context",       "fixed tail", "masked",
        "fields",          "edge"};
    static_assert(base::size(labels) == size_t(ScanKind::edge) + 1);
    return labels[size_t(kind)];
  }

  static diagnostics::BytePlan plan(const bytes::Regex& re) {
    constexpr rexc::View probes[]{
        "simple",  "direct",  "sparse column", "separator",
        "branch",  "ordered", "dictionary",    "literal",
        "whole",   "chain",   "one pass",      "lines",
        "end run", "window",  "choice",        "general"};
    constexpr rexc::View starts[]{
        "normal",     "fixed boundary", "suffix",      "short pair",
        "dictionary", "short literal",  "short class", "short context",
        "short tail", "leading run",    "required",    "branch",
        "fixed",      "compact",        "whole"};
    static_assert(base::size(probes) == size_t(EntryPlan::Probe::general) + 1);
    static_assert(base::size(starts) ==
                  size_t(EntryPlan::RangeStart::whole) + 1);
    const auto& entry = re.data->routes;
    return {name(re.data->scan),
            entry.guard_heads()   ? "heads or witness"
            : entry.use_witness() ? "witness"
                                  : "none",
            probes[size_t(entry.probe)], starts[size_t(entry.range_start)]};
  }

  struct Recorder {
    base::Text& path;

    void operator()(rexc::View label) const {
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
inline size_t code_size(const bytes::Regex& re) {
  return detail::Diagnostics::bytes(re);
}

inline size_t code_size(const Regex& re) {
  return detail::Diagnostics::bytes(re);
}

inline BytePlan plan(const bytes::Regex& re) {
  return detail::Diagnostics::plan(re);
}

// Run one actual search. Only the diagnostic call constructs a string.
// As with search(), the returned views borrow text.
template <class R>
inline auto trace_search(const R& re, rexc::View text, size_t pos = 0) {
  base::Text path;
  auto match = detail::Diagnostics::search(re, text, pos, {path});
  return SearchTrace{base::move(match), base::move(path)};
}

}  // namespace rexc::diagnostics

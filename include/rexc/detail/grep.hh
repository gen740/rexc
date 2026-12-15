#pragma once
#include "bytes_dynamic.hh"

namespace rexc::detail {

// A mandatory byte can locate a candidate line even when the rest of
// the expression could consume a newline. Verify each such line once.
inline size_t matching_lines(View text, const auto& re, const Required& req) {
  size_t count = 0;
  const bool filter = req.byte >= 0 && req.byte < Required::digits &&
                      req.byte != '\n' && req.other < 0;
  while (!text.empty()) {
    size_t at = 0;
    if (filter) {
      for (;;) {
        at = text.find(char(req.byte), at);
        if (at == View::npos) return count;
        if (req.a.accepts(text, at + 1)) break;
        ++at;
      }
    }
    auto end = text.find('\n', at);
    auto line = text.substr(0, end);
    if (at) line.remove_prefix(line.rfind('\n', at) + 1);
    if (end != View::npos && line.ends_with('\r')) line.remove_suffix(1);
    count += re.contains(line);
    if (end == View::npos) break;
    text.remove_prefix(end + 1);
  }
  return count;
}

// Whole words cannot cross CR or LF. Count a line once even when it
// contains several hits, scanning disjoint gaps for line breaks.
inline size_t word_lines(View s, auto scan) {
  size_t total = 0, next = 0;
  scan([&](size_t start, size_t length) {
    if (start >= next) {
      ++total;
      auto end = s.find('\n', start + length);
      if (end == View::npos) return true;
      next = end + 1;
    }
    return false;
  });
  return total;
}

// Internal line counting for grep workloads. Keep this out of the public
// headers and allow byte-only callers to omit the Unicode tables.
struct Grep {
  static size_t count(const bytes::Regex& re, View text) {
    const auto& data = *re.data;
    if (data.edge.kind == EdgeScan::word_run)
      return word_lines(text, [&](auto emit) {
        WordRuns::each(text, data.edge.length, emit);
      });
    return matching_lines(text, re, data.prefilter.required);
  }

  static size_t count(const auto& re, View text) {
    const auto& plan = *re.plan;
    if (plan.words.minimum)
      return word_lines(text,
                        [&](auto emit) { plan.words.each(text, 0, emit); });
    return matching_lines(text, re, plan.required);
  }
};

}  // namespace rexc::detail

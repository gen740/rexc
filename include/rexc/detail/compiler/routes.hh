#pragma once
#include <cstddef>
#include <cstdint>

namespace rexc::detail {

// Values only. No references into a movable program, code pointers or caches.
struct EntryPlan {
  // Select the existence kernel once, after all early compilation exits.
  enum class Probe : unsigned char {
    simple,
    direct,
    sparse_column,
    separator,
    branch,
    ordered,
    dictionary,
    literal,
    whole,
    chain,
    one_pass,
    lines,
    end_run,
    window,
    choice,
    general
  };

  enum class RangeStart : unsigned char {
    normal,
    fixed_boundary,
    suffix,
    short_pair,
    dictionary,
    short_literal,
    short_class,
    short_context,
    short_tail,
    leading_run,
    required,
    branch,
    fixed,
    compact,
    whole
  };

  enum class Filter : unsigned char { none, witness, guarded };

  Probe probe = Probe::general;
  RangeStart range_start = RangeStart::normal;
  Filter filter = Filter::none;

  constexpr bool use_witness() const { return filter != Filter::none; }

  constexpr bool guard_heads() const { return filter == Filter::guarded; }

  // Zero disables the optional last-byte check for a leading run.
  std::uint8_t leading_end = 0;
  // Keep the two predicate IDs next to the dispatch tags.
  std::uint16_t leading_skip = 0, leading_need = 0;
};

// A byte witness supplies only a lower bound, never a match. Separate the
// contract for unanchored span recovery from the cost of choosing it.
struct WitnessFacts {
  bool captures;
  bool assertions;
  bool unbounded;
  bool leading_run;
  bool hot_loop;
  bool deterministic_delimiter;

  constexpr bool permits_span_rows() const { return !captures && !assertions; }
};

// Candidate selection must never advance beyond the first admissible
// start. At a nonzero offset only the restartable head filter is legal.
struct SearchPolicy {
  static constexpr std::size_t witness_min = 256;
  static constexpr std::size_t rows_min = 512;
  static constexpr std::size_t short_range_max = 96;

  static constexpr bool use_span_rows(WitnessFacts facts,
                                      std::size_t remaining) {
    return facts.permits_span_rows() && remaining >= rows_min &&
           facts.unbounded && (!facts.hot_loop || facts.leading_run) &&
           !facts.deterministic_delimiter;
  }

  enum class FilterStep { skip, heads, witness };

  static constexpr FilterStep filter(EntryPlan::Filter available,
                                     std::size_t size, std::size_t start) {
    if (available == EntryPlan::Filter::none) return FilterStep::skip;
    if (start == 0 && size >= witness_min) return FilterStep::witness;
    return available == EntryPlan::Filter::guarded ? FilterStep::heads
                                                   : FilterStep::skip;
  }
};

// Compiles away in ordinary calls. The opt-in diagnostic supplies its own
// observer to the same search implementation, including nested byte searches.
struct IgnoreRoute {
  constexpr void operator()(auto) const noexcept {}
};

}  // namespace rexc::detail

#pragma once

#include "mixed_cases.hh"
#include "prose_cases.hh"
#include "records.hh"
#include "text_cases.hh"

namespace edges {

struct Corpus {
  string_view name;
  std::vector<Case> (*make)();
};

inline constexpr Corpus corpora[] = {{"main", cases},
                                     {"text", text_cases},
                                     {"prose", prose_cases},
                                     {"records", record_cases},
                                     {"mixed", mixed_cases}};

}  // namespace edges

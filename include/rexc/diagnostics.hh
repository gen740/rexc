#pragma once
#include "dynamic.hh"

namespace rexc::detail {

struct Diagnostics {
  static std::size_t bytes(const bytes::Regex& re) { return re.code_size(); }

  static std::size_t bytes(const unicode::Regex& re) {
    return re.plan->byte_plan ? bytes(*re.plan->byte_plan) : 0;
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

}  // namespace rexc::diagnostics

#pragma once
#include <optional>
#include <utility>

#include "program.hh"

namespace rexc::detail {

template <class Regex>
class CompileResult {
  std::optional<Regex> value;
  Error failure{};

 public:
  explicit CompileResult(Regex re) : value(std::move(re)) {}

  explicit CompileResult(Error error) : failure(error) {}

  explicit operator bool() const { return value.has_value(); }

  const Regex& operator*() const { return value.value(); }

  const Regex* operator->() const { return &value.value(); }

  Error error() const { return failure; }
};

}  // namespace rexc::detail

#pragma once
#include "../base/util.hh"
#include "../compiler/program.hh"

namespace rexc::detail {

struct NoJit {
  explicit constexpr NoJit() = default;
};

template <class Regex>
class CompileResult {
  base::Option<Regex> value;
  Error failure{};

 public:
  explicit CompileResult(Regex re) : value(base::move(re)) {}

  explicit CompileResult(Error error) : failure(error) {}

  explicit operator bool() const { return value.has_value(); }

  const Regex& operator*() const { return value.value(); }

  const Regex* operator->() const { return &value.value(); }

  Error error() const { return failure; }
};

template <class Regex, class... Options>
CompileResult<Regex> compile_pattern(View pattern, Options... options) {
  Error error{};
  Regex regex(pattern, &error, options...);
  if (error.detail.data()) return CompileResult<Regex>{error};
  return CompileResult<Regex>{base::move(regex)};
}

}  // namespace rexc::detail

namespace rexc {

// Opt out of native code generation while retaining SIMD scans.
inline constexpr detail::NoJit no_jit{};

}  // namespace rexc

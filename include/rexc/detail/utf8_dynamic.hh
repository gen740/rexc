#pragma once
#include "bytes_dynamic.hh"
#include "utf8_expression.hh"

namespace rexc::utf8 {

using Regex = impl::Expression<rexc::bytes::Regex>;

using Result = detail::CompileResult<Regex>;

inline Result compile(std::string_view pattern,
                      Backend backend = Backend::automatic) {
  impl::Lower b{pattern};
  try {
    b.build();
  } catch (Error e) {
    return Result{e};
  }
  b.bytes.push_back(0);
  auto r = rexc::bytes::compile({b.bytes.data(), b.bytes.size() - 1}, backend);
  if (!r) {
    auto e = r.error();
    e.offset =
        e.offset < b.offsets.size() ? b.offsets[e.offset] : pattern.size();
    return Result{e};
  }
  return Result{Regex{*r}};
}

}  // namespace rexc::utf8

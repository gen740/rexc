#pragma once
#include "dynamic.hh"
#include "detail/utf8_expression.hh"

namespace rexc::utf8 {

using Regex = impl::Expression<rexc::Regex>;

struct Result {
  std::optional<Regex> value;
  Error failure{};

  explicit operator bool() const { return value.has_value(); }

  const Regex& operator*() const { return value.value(); }

  const Regex* operator->() const { return &value.value(); }

  Error error() const { return failure; }
};

inline Result compile(std::string_view pattern,
                      Backend backend = Backend::automatic) {
  impl::Lower b{pattern};
  try {
    b.build();
  } catch (Error e) {
    return {{}, e};
  }
  b.bytes.push_back(0);
  auto r = rexc::compile({b.bytes.data(), b.bytes.size() - 1}, backend);
  if (!r) {
    auto e = r.error();
    e.offset =
        e.offset < b.offsets.size() ? b.offsets[e.offset] : pattern.size();
    return {{}, e};
  }
  return {Regex{*r}, {}};
}

}  // namespace rexc::utf8

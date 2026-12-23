#pragma once
#include <tuple>

#include "detail/api/static_match.hh"

namespace std {

template <rexc::Literal P, const auto& G, class R>
struct tuple_size<rexc::detail::StaticMatch<P, G, R>>
    : integral_constant<size_t, G.names.size()> {};

template <size_t I, rexc::Literal P, const auto& G, class R>
struct tuple_element<I, rexc::detail::StaticMatch<P, G, R>> {
  using type = rexc::View;
};

}  // namespace std

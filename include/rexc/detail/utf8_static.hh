#pragma once
#include "lower_static.hh"
#include "utf8_expression.hh"

namespace rexc::utf8 {

template <Literal P>
inline constexpr auto regex =
    impl::Expression{rexc::bytes::regex<impl::lower<P>()>};

}  // namespace rexc::utf8

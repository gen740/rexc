#pragma once
#include "../base/view.hh"
#include "../engine/run.hh"

namespace rexc {

template <size_t N>
struct Literal {
  char data[N];
  constexpr Literal(const char (&s)[N]);
  constexpr rexc::View view() const;
};

template <size_t N>
constexpr Literal<N>::Literal(const char (&s)[N]) {
  base::copy_n(s, N, data);
}

template <size_t N>
constexpr rexc::View Literal<N>::view() const {
  return {data, N - 1};
}

}  // namespace rexc

namespace rexc::detail {

// Only the matching engine may write capture slots. Both graph formats
// expose the same immutable name table, including the whole match at zero.
template <Literal P, const auto& Graph, class Owner>
class StaticMatch {
  friend Owner;
  base::Array<Capture, Graph.names.size()> values{};

 public:
  static constexpr auto count = Graph.names.size();

  template <size_t I>
  constexpr View get() const {
    return group<I>();
  }

  constexpr explicit operator bool() const { return bool(values[0]); }

  constexpr View view() const { return values[0].value(); }

  constexpr Capture operator[](size_t i) const {
    return i < values.size() ? values[i] : Capture{};
  }

  constexpr Capture operator[](View name) const {
    return (*this)[detail::lookup(P.view(), Graph.names, name)];
  }

  template <size_t I>
  constexpr View group() const {
    static_assert(I < count, "capture index out of range");
    return values[I].value();
  }

  template <Literal Name>
  constexpr View group() const {
    constexpr auto i = detail::lookup(P.view(), Graph.names, Name.view());
    static_assert(i < count, "unknown capture name");
    return group<i>();
  }
};

}  // namespace rexc::detail

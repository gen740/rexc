#pragma once
#include <rexc/bytes.hh>
#include <rexc/detail/compiler/lower_static.hh>
#include <string_view>
#include <utility>
#include <vector>

// Exercise UTF-8 lowering in isolation, bypassing the Unicode planner and
// its scalar fallback so invalid expansions cannot pass unnoticed.
namespace rexc::utf8 {
namespace impl {

// Preserve byte-compiler error offsets for the lowering tests.
struct MappedBytes : DynamicBytes {
  std::vector<size_t> offsets{};

  constexpr void append(char c, size_t origin) {
    DynamicBytes::append(c, origin);
    offsets.push_back(origin);
  }
};

template <class R>
class Expression {
  friend struct detail::Range<Expression>;
  R re;
  using Match = decltype(re.match(View{}));

  // Validate once per traversal, then search the original buffer directly.
  constexpr Match first(View s, detail::RangeCursor<Expression>&) const {
    return valid(s) ? re.search(s) : Match{};
  }

  constexpr void advance(View s, size_t pos, Match& m,
                         detail::RangeCursor<Expression>&) const {
    m = re.search(s, boundary(s, pos));
  }

 public:
  constexpr explicit Expression(R r) : re(std::move(r)) {}

  constexpr Match match(View s) const {
    return valid(s) ? re.match(s) : Match{};
  }

  constexpr Match prefix(View s) const {
    auto m = re.prefix(s);
    return m && valid(m.view()) ? m : Match{};
  }

  constexpr Match search(View s, size_t i = 0) const {
    if (i > s.size()) return {};
    auto m = re.search(s, boundary(s, i));
    if (!m || s.empty()) return m;
    auto end = detail::match_end(s, m.view());
    return valid(s.substr(0, end)) ? m : Match{};
  }

  constexpr bool test(View s) const { return valid(s) && re.test(s); }

  constexpr detail::Range<Expression> find_all(View s) const {
    return {*this, s};
  }
};

}  // namespace impl

template <Literal P>
inline constexpr auto regex =
    impl::Expression{rexc::bytes::regex<impl::lower<P>()>};

using Regex = impl::Expression<rexc::bytes::Regex>;

using Result = detail::CompileResult<Regex>;

template <class... Options>
inline Result compile(std::string_view pattern, Options... options) {
  impl::Lower<impl::MappedBytes> b{pattern};
  try {
    b.build();
  } catch (Error e) {
    return Result{e};
  }
  auto r = rexc::bytes::compile(b.view(), options...);
  if (!r) {
    auto e = r.error();
    e.offset =
        e.offset < b.offsets.size() ? b.offsets[e.offset] : pattern.size();
    return Result{e};
  }
  return Result{Regex{*r}};
}

}  // namespace rexc::utf8

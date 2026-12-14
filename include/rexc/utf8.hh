#pragma once

#include "detail/utf8_lower.hh"

namespace rexc::utf8 {
namespace impl {

template <class R>
struct All {
  R re;
  View text;
  using Match = decltype(re.match(text));

  struct Iterator {
    using value_type = Match;
    using difference_type = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;
    const All* range;
    Match current;

    constexpr const Match& operator*() const { return current; }

    constexpr bool operator==(std::default_sentinel_t) const { return !current; }

    constexpr Iterator& operator++() {
      auto v = current.view(), s = range->text;
      size_t end = s.empty() ? 0 : size_t(v.data() - s.data()) + v.size();
      if (v.empty() && end == s.size())
        current = {};
      else
        current = range->re.search_from(s, boundary(s, end + v.empty()));
      return *this;
    }

    constexpr void operator++(int) { ++*this; }
  };

  constexpr Iterator begin() const {
    return {this, valid(text) ? re.search(text) : Match{}};
  }

  constexpr std::default_sentinel_t end() const { return {}; }
};

template <class R>
class Expression {
  R re;
  using Match = decltype(re.match(View{}));

 public:
  constexpr explicit Expression(R r) : re(std::move(r)) {}

  constexpr Match match(View s) const {
    return valid(s) ? re.match(s) : Match{};
  }

  constexpr Match prefix(View s) const {
    auto m = re.prefix(s);
    return m && valid(m.view()) ? m : Match{};
  }

  constexpr Match search(View s) const { return search_from(s, 0); }

  constexpr Match search_from(View s, size_t i) const {
    if (i > s.size()) return {};
    auto m = re.search_from(s, boundary(s, i));
    if (!m || s.empty()) return m;
    auto v = m.view();
    auto end = size_t(v.data() - s.data()) + v.size();
    return valid(s.substr(0, end)) ? m : Match{};
  }

  constexpr bool test(View s) const { return valid(s) && re.test(s); }

  constexpr bool operator()(View s) const { return test(s); }

  constexpr auto find_all(View s) const { return All<R>{re, s}; }

  constexpr size_t capture_count() const { return re.capture_count(); }
};

}  // namespace impl

template <Literal P>
inline constexpr auto regex = impl::Expression{rexc::regex<impl::lower<P>()>};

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

#pragma once
#include <string_view>
#include <utility>
#include "lines.hh"
#if CTRE_ENGINE
#if SCALARS
#include <ctre-unicode.hpp>
#else
#include <ctre.hpp>
#endif
#elif SCALARS
#include <rexc/static.hh>
#else
#include <rexc/bytes.hh>
#endif

using View = std::string_view;
using std::size_t;

// Each instantiation has exactly one compiled pattern. Apply the same
// non-overlap and empty-match rules as the runtime adapters.
#if CTRE_ENGINE
template <ctll::fixed_string P, bool Caps, class F>
#else
template <rexc::Literal P, bool Caps, class F>
#endif
void each(View s, F emit) {
  size_t previous = View::npos;
#if CTRE_ENGINE
#if MULTILINE
  constexpr auto re = ctre::multiline_search<P>;
#else
  constexpr auto re = ctre::search<P>;
#endif
  for (size_t pos = 0; pos <= s.size();) {
#if SCALARS
    std::u8string_view u(reinterpret_cast<const char8_t*>(s.data()), s.size());
    auto m = re.template exec_with_result_iterator<const char8_t*>(
        ctre::utf8_range(u).begin(), ctre::utf8_range(u.substr(pos)).begin(),
        ctre::utf8_range(u).end());
#else
    auto m = re.template exec_with_result_iterator<const char*>(
        s.data(), s.data() + pos, s.data() + s.size());
#endif
    if (!m) break;
    auto raw = m.to_view();
    View hit(reinterpret_cast<const char*>(raw.data()), raw.size());
    size_t groups = 1;
    if constexpr (Caps) {
      [&]<size_t... I>(std::index_sequence<I...>) {
        ((groups += bool(m.template get<I + 1>())), ...);
      }(std::make_index_sequence<m.count() - 1>{});
    }
    size_t end = size_t(hit.data() - s.data()) + hit.size();
    if (!hit.empty() || end != previous)
      if (emit(hit, groups)) return;
    previous = end;
    pos = end + hit.empty();
#if SCALARS
    while (pos < s.size() && (s[pos] & 0xc0) == 0x80) ++pos;
#endif
  }
#else
#if SCALARS
  constexpr auto re = rexc::regex<P>;
#else
  constexpr auto re = rexc::bytes::regex<P>;
#endif
  for (const auto& m : re.find_all(s)) {
    auto hit = m.view();
    size_t groups = 1;
    if constexpr (Caps)
      for (size_t i = 1; i <= re.capture_count(); ++i)
        groups += m[i].has_value();
    size_t end = size_t(hit.data() - s.data()) + hit.size();
    if (!hit.empty() || end != previous)
      if (emit(hit, groups)) return;
    previous = end;
  }
#endif
}

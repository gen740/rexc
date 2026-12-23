#pragma once
#include "../base/view.hh"

namespace rexc {

// A raw null pointer is always absent. A view-based API can supply stable
// backing for a successful match on a default-constructed empty view.
struct Capture {
 private:
  inline static constexpr char empty_subject[] = "";

 public:
  const char* pointer = nullptr;
  size_t length = 0;

  constexpr Capture() = default;

  constexpr Capture(const char* p, size_t n) noexcept
      : pointer(p), length(p ? n : 0) {}

  // Guard the C string before any implicit string_view length scan.
  constexpr explicit Capture(const char* s) noexcept
      : Capture(s, s ? View(s).size() : 0) {}

  constexpr Capture(View value) noexcept
      : pointer(!value.empty() || value.data() ? value.data() : empty_subject),
        length(value.size()) {}

  constexpr explicit operator bool() const noexcept {
    return pointer != nullptr;
  }

  constexpr bool has_value() const noexcept { return bool(*this); }

  // Absence already stores the default view's {nullptr, 0}. Reading the
  // view needs no sentinel check, even for a fixed-width capture.
  constexpr View value() const noexcept { return View::slice(pointer, length); }

  constexpr View value_or(View other) const noexcept {
    return *this ? value() : other;
  }

  constexpr void reset() noexcept { *this = Capture{}; }

  constexpr View operator*() const noexcept { return value(); }

  struct Arrow {
    View view;

    constexpr const View* operator->() const noexcept { return &view; }
  };

  constexpr Arrow operator->() const noexcept { return {value()}; }

  friend constexpr bool operator==(Capture a, decltype(nullptr)) noexcept {
    return !a;
  }

  friend constexpr bool operator==(Capture a, View b) {
    // Only an empty comparison needs to distinguish absence from a match.
    return (!b.empty() || a) && a.value() == b;
  }

  constexpr bool operator==(const Capture& other) const {
    return bool(*this) == bool(other) && (!*this || value() == other.value());
  }
};

static_assert(sizeof(Capture) == sizeof(View));

namespace detail {

using rexc::Capture;

constexpr size_t lookup(View pattern, const auto& names, View name) {
  for (size_t i = 1; i < names.size(); ++i) {
    auto n = names[i];
    if (n.length && pattern.substr(n.offset, n.length) == name) return i;
  }
  return names.size();
}

// A successful match borrows its subject. Avoid subtracting null pointers
// when the subject is a default-constructed string_view.
constexpr size_t match_end(View text, View hit) {
  return text.empty() ? 0 : size_t(hit.data() - text.data()) + hit.size();
}

// Report a terminal empty match once. Otherwise advance at least one byte.
// The engine rounds the next offset to a scalar boundary when required.
constexpr size_t next_offset(View text, View hit) {
  auto end = match_end(text, hit);
  if (!hit.empty()) return end;
  return end == text.size() ? View::npos : end + 1;
}

}  // namespace detail
}  // namespace rexc

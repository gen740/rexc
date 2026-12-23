#pragma once
#include "util.hh"

namespace rexc {
namespace detail {

template <class T>
concept CString = __is_same(T, char*) || __is_same(T, const char*) ||
                  __is_same(T, decltype(nullptr));

}

// A counted, borrowed slice. No terminator, padding or allocation is needed.
class View {
  const char* ptr = nullptr;
  size_t len = 0;

  // Copies of a checked view (including subranges) already satisfy
  // the invariant that a null pointer has length zero.
  friend struct Capture;

  static constexpr View slice(const char* p, size_t n) noexcept {
    View v;
    v.ptr = p;
    v.len = n;
    return v;
  }

 public:
  using value_type = char;
  static constexpr size_t npos = size_t(-1);

  constexpr View() noexcept = default;

  constexpr View(const char* p, size_t n) noexcept : ptr(p), len(p ? n : 0) {}

  constexpr View(const char* s) noexcept
      : View(s, s ? __builtin_strlen(s) : 0) {}

  template <class S>
    requires requires(const S& s) {
      static_cast<const char*>(s.data());
      size_t(s.size());
    }
  constexpr View(const S& s) noexcept : ptr(s.data()), len(s.size()) {}

  // String views with a traits type can borrow the same range. Owning
  // strings have an allocator and are never constructed implicitly.
  template <class S>
    requires(
        requires(const char* p, size_t n) {
          typename S::traits_type;
          S(p, n);
        } && !requires { typename S::allocator_type; })
  constexpr operator S() const noexcept {
    return S(ptr, len);
  }

  constexpr const char* data() const noexcept { return ptr; }

  constexpr const char* begin() const noexcept { return ptr; }

  constexpr const char* end() const noexcept { return ptr + len; }

  constexpr size_t size() const noexcept { return len; }

  constexpr size_t length() const noexcept { return len; }

  constexpr bool empty() const noexcept { return !len; }

  constexpr char operator[](size_t i) const noexcept { return ptr[i]; }

  constexpr char front() const noexcept { return *ptr; }

  constexpr char back() const noexcept { return ptr[len - 1]; }

  constexpr void remove_prefix(size_t n) noexcept {
    ptr += n;
    len -= n;
  }

  constexpr void remove_suffix(size_t n) noexcept { len -= n; }

  constexpr View substr(size_t pos, size_t n = npos) const noexcept {
    if (pos > len) return {};
    return slice(ptr + pos, base::min(n, len - pos));
  }

  constexpr int compare(View b) const noexcept {
    auto n = base::min(len, b.len);
    // GCC cannot constant-evaluate memcmp on every non-string subrange.
    if (__builtin_is_constant_evaluated()) {
      for (size_t i = 0; i < n; ++i)
        if (ptr[i] != b.ptr[i])
          return int(static_cast<unsigned char>(ptr[i])) -
                 int(static_cast<unsigned char>(b.ptr[i]));
    } else if (n) {
      if (int r = __builtin_memcmp(ptr, b.ptr, n)) return r;
    }
    return (len > b.len) - (len < b.len);
  }

  constexpr int compare(size_t i, size_t n, View other, size_t j,
                        size_t m) const {
    return substr(i, n).compare(other.substr(j, m));
  }

  friend constexpr bool operator==(View a, View b) noexcept {
    if (__builtin_is_constant_evaluated())
      return a.len == b.len && a.compare(b) == 0;
    return a.len == b.len &&
           (!a.len || __builtin_memcmp(a.ptr, b.ptr, a.len) == 0);
  }

  template <class S>
    requires requires(const S& v) {
      typename S::traits_type;
      View(v);
    }
  friend constexpr bool operator==(View a, const S& b) noexcept {
    return a == View(b);
  }

  friend constexpr bool operator<(View a, View b) noexcept {
    return a.compare(b) < 0;
  }

  constexpr bool starts_with(View v) const noexcept {
    return len >= v.len && slice(ptr, v.len) == v;
  }

  constexpr bool starts_with(char c) const noexcept {
    return len && front() == c;
  }

  constexpr bool ends_with(View v) const noexcept {
    return len >= v.len && slice(end() - v.len, v.len) == v;
  }

  constexpr bool ends_with(char c) const noexcept { return len && back() == c; }

  constexpr size_t find(char c, size_t pos = 0) const noexcept {
    if (pos >= len) return npos;
    if (!__builtin_is_constant_evaluated()) {
      auto q =
          static_cast<const char*>(__builtin_memchr(ptr + pos, c, len - pos));
      return q ? size_t(q - ptr) : npos;
    }
    for (; pos < len; ++pos)
      if (ptr[pos] == c) return pos;
    return npos;
  }

  constexpr size_t find(View s, size_t pos = 0) const noexcept {
    if (!s.len) return pos <= len ? pos : npos;
    if (len < s.len) return npos;
    while (pos <= len - s.len) {
      pos = find(s.front(), pos);
      if (pos > len - s.len) break;
      if (substr(pos, s.len) == s) return pos;
      ++pos;
    }
    return npos;
  }

  constexpr size_t rfind(char ch) const noexcept {
    for (size_t i = len; i; --i)
      if (ptr[i - 1] == ch) return i - 1;
    return npos;
  }

  constexpr size_t rfind(View s) const noexcept {
    if (s.len > len) return npos;
    for (size_t i = len - s.len;; --i) {
      if (substr(i, s.len) == s) return i;
      if (!i) return npos;
    }
  }

  constexpr size_t find_first_of(View choices, size_t pos = 0) const noexcept {
    for (; pos < len; ++pos)
      if (choices.find(ptr[pos]) != npos) return pos;
    return npos;
  }

  constexpr size_t find_first_not_of(View choices,
                                     size_t pos = 0) const noexcept {
    for (; pos < len; ++pos)
      if (choices.find(ptr[pos]) == npos) return pos;
    return npos;
  }

  template <class Stream>
    requires requires(Stream& out) { out.write("", 0); }
  friend Stream& operator<<(Stream& out, View v) {
    if (v.len) out.write(v.ptr, v.len);
    return out;
  }
};

}  // namespace rexc

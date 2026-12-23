#pragma once
#include <stddef.h>
#include <stdint.h>

namespace rexc::base {

template <class T>
struct Unref {
  using type = T;
};

template <class T>
struct Unref<T&> {
  using type = T;
};

template <class T>
struct Unref<T&&> {
  using type = T;
};

template <class T>
struct Unqualify {
  using type = T;
};

template <class T>
struct Unqualify<const T> {
  using type = T;
};
template <class T>
using remove_const_t = typename Unqualify<T>::type;
template <class T>
using remove_cv_t = remove_const_t<T>;
template <class T>
using remove_cvref_t = remove_const_t<typename Unref<T>::type>;
template <class A, class B>
inline constexpr bool is_same_v = __is_same(A, B);

template <bool Choose, class A, class B>
struct Select {
  using type = A;
};

template <class A, class B>
struct Select<false, A, B> {
  using type = B;
};
template <bool Choose, class A, class B>
using conditional_t = typename Select<Choose, A, B>::type;

template <class T>
constexpr auto&& move(T&& v) noexcept {
  return static_cast<typename Unref<T>::type&&>(v);
}

template <class T>
constexpr void swap(T& a, T& b) {
  T t = base::move(a);
  a = base::move(b);
  b = base::move(t);
}

template <class T, class U>
constexpr T exchange(T& a, U&& b) {
  T prev = base::move(a);
  a = static_cast<U&&>(b);
  return prev;
}

template <class T, class U>
struct Pair {
  T first;
  U second;

  constexpr bool operator<(const Pair& b) const {
    return first < b.first || (!(b.first < first) && second < b.second);
  }

  constexpr bool operator==(const Pair&) const = default;
};
template <class T, class U>
Pair(T, U) -> Pair<T, U>;

template <size_t... I>
struct Indices {};
#if defined(__clang__)
template <class T, T... I>
using BuildIndices = Indices<I...>;
template <size_t N>
using MakeIndices = __make_integer_seq<BuildIndices, size_t, N>;
#else
template <size_t N>
using MakeIndices = Indices<__integer_pack(N)...>;
#endif

template <class T, size_t N>
struct Array {
  T items[N];

  constexpr T* data() { return items; }

  constexpr const T* data() const { return items; }

  static constexpr size_t size() { return N; }

  static constexpr bool empty() { return !N; }

  constexpr T& operator[](size_t i) { return items[i]; }

  constexpr const T& operator[](size_t i) const { return items[i]; }

  constexpr T* begin() { return data(); }

  constexpr const T* begin() const { return data(); }

  constexpr T* end() { return data() + N; }

  constexpr const T* end() const { return data() + N; }

  constexpr T& front() { return *items; }

  constexpr const T& front() const { return *items; }

  constexpr T& back() { return items[N - 1]; }

  constexpr const T& back() const { return items[N - 1]; }

  constexpr void fill(const T& v) {
    for (size_t i = 0; i < N; ++i) items[i] = v;
  }

  constexpr bool operator==(const Array&) const = default;
};

template <class T>
struct Array<T, 0> {
  static constexpr size_t size() { return 0; }

  static constexpr bool empty() { return true; }

  static constexpr T* data() { return nullptr; }

  static constexpr T* begin() { return nullptr; }

  static constexpr T* end() { return nullptr; }

  constexpr T& operator[](size_t) const { __builtin_trap(); }

  constexpr void fill(const T&) {}

  constexpr bool operator==(const Array&) const = default;
};
template <class T, class... U>
Array(T, U...) -> Array<T, 1 + sizeof...(U)>;

template <class T>
class Span {
  T* ptr = nullptr;
  size_t length = 0;

 public:
  constexpr Span() = default;

  constexpr Span(T* p, size_t n) : ptr(p), length(n) {}

  template <size_t N>
  constexpr Span(T (&items)[N]) : Span(items, N) {}

  template <class C>
  constexpr Span(const C& v)
    requires requires {
      static_cast<T*>(v.data());
      v.size();
    }
      : Span(v.data(), v.size()) {}

  constexpr T* data() const { return ptr; }

  constexpr size_t size() const { return length; }

  constexpr size_t size_bytes() const { return length * sizeof(T); }

  constexpr bool empty() const { return !length; }

  constexpr T& operator[](size_t i) const { return ptr[i]; }

  constexpr T& front() const { return *ptr; }

  constexpr T& back() const { return ptr[length - 1]; }

  constexpr T* begin() const { return ptr; }

  constexpr T* end() const { return ptr + length; }

  constexpr Span subspan(size_t pos, size_t count) const {
    return {ptr + pos, count};
  }

  constexpr Span subspan(size_t pos) const { return {ptr + pos, length - pos}; }
};
template <class C>
Span(const C& v) -> Span<const remove_cvref_t<decltype(v[0])>>;

template <class T, size_t N>
constexpr size_t size(const T (&)[N]) {
  return N;
}

template <class T, size_t N>
constexpr T* begin(T (&a)[N]) {
  return a;
}

template <class T, size_t N>
constexpr T* end(T (&a)[N]) {
  return a + N;
}

constexpr size_t size(const auto& v) { return v.size(); }

constexpr auto begin(auto& v) { return v.begin(); }

constexpr auto end(auto& v) { return v.end(); }

template <class T>
constexpr T min(T x, T y) {
  return y < x ? y : x;
}

template <class T>
constexpr T max(T x, T y) {
  return x < y ? y : x;
}

template <class T>
constexpr T clamp(T v, T lo, T hi) {
  return min(max(v, lo), hi);
}

template <class T, class U>
constexpr T bit_cast(const U& s) {
  return __builtin_bit_cast(T, s);
}

inline constexpr bool little_endian = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;

template <class T>
constexpr int popcount(T n) {
  return __builtin_popcountll(n);
}

template <class T>
constexpr int countr_zero(T n) {
  if (!n) return 8 * sizeof(T);
  if constexpr (sizeof(T) <= 4)
    return __builtin_ctz(n);
  else
    return __builtin_ctzll(n);
}

template <class T>
constexpr int countl_zero(T n) {
  if (!n) return 8 * sizeof(T);
  if constexpr (sizeof(T) <= 4)
    return __builtin_clz(n) - int(32 - 8 * sizeof(T));
  else
    return __builtin_clzll(n);
}

template <class T>
constexpr int countr_one(T n) {
  return base::countr_zero(T(~n));
}

template <class T>
constexpr int countl_one(T n) {
  return base::countl_zero(T(~n));
}

template <class T>
constexpr int bit_width(T n) {
  return int(8 * sizeof(T)) - base::countl_zero(n);
}

template <class T>
constexpr T rotl(T n, int bits) {
  return (n << bits) | (n >> (sizeof(T) * 8 - bits));
}

template <class A, class B>
constexpr void fill(A* a, A* last, const B& v) {
  for (; a != last; ++a) *a = v;
}

template <class A, class B>
constexpr void fill_n(A* a, size_t n, const B& v) {
  for (size_t i = 0; i < n; ++i) a[i] = v;
}

template <class A, class B>
constexpr B* copy_n(const A* a, size_t n, B* dst) {
  if constexpr (__is_same(A, B) && __is_trivially_copyable(A)) {
    if (!__builtin_is_constant_evaluated() && n) {
      __builtin_memmove(dst, a, sizeof(A) * n);
      return dst + n;
    }
  }
  for (size_t i = 0; i < n; ++i) dst[i] = a[i];
  return dst + n;
}

template <class A, class B>
constexpr B* copy(const A* a, const A* last, B* dst) {
  return base::copy_n(a, size_t(last - a), dst);
}

template <class A, class B>
constexpr bool equal(A a, A last, B b) {
  for (; a != last; ++a, ++b)
    if (!(*a == *b)) return false;
  return true;
}

template <class A, class B, class Pred>
constexpr bool equal(A a, A last, B b, Pred test) {
  for (; a != last; ++a, ++b)
    if (!test(*a, *b)) return false;
  return true;
}

template <class A, class B>
constexpr auto mismatch(A a, A last, B b) {
  while (a != last && *a == *b) {
    ++a;
    ++b;
  }
  return Pair{a, b};
}

template <class A>
constexpr A find(A a, A last, const auto& v) {
  while (a != last && *a != v) ++a;
  return a;
}

template <class A>
constexpr A find_if(A a, A last, auto pred) {
  while (a != last && !pred(*a)) ++a;
  return a;
}

template <class A>
constexpr bool all_of(A a, A last, auto pred) {
  for (; a != last; ++a)
    if (!pred(*a)) return false;
  return true;
}

template <class A>
constexpr bool any_of(A a, A last, auto pred) {
  return base::find_if(a, last, pred) != last;
}

template <class A>
constexpr bool none_of(A a, A last, auto pred) {
  return base::find_if(a, last, pred) == last;
}

template <class A>
constexpr size_t count(A a, A last, const auto& v) {
  size_t n = 0;
  for (; a != last; ++a) n += (*a == v);
  return n;
}

template <class A>
constexpr A max_element(A a, A last) {
  auto best = a;
  for (; a != last; ++a)
    if (*best < *a) best = a;
  return best;
}

template <class A>
constexpr A lower_bound(A a, A last, const auto& v, auto less) {
  while (a != last) {
    auto mid = a + (last - a) / 2;
    if (less(*mid, v))
      a = mid + 1;
    else
      last = mid;
  }
  return a;
}

template <class T>
constexpr T* unique(T* p, T* end) {
  if (p == end) return p;
  auto out = p;
  while (++p != end)
    if (*p != *out) *++out = *p;
  return out + 1;
}

// Bounded stack and O(n log n) worst-case work even for user-supplied classes.
template <class T, class Less>
constexpr void sort(T* a, T* end, Less less) {
  auto sift = [&](size_t parent, size_t n) {
    T x = base::move(a[parent]);
    for (size_t child = parent * 2 + 1; child < n; child = parent * 2 + 1) {
      if (child + 1 < n && less(a[child], a[child + 1])) ++child;
      if (!less(x, a[child])) break;
      a[parent] = base::move(a[child]);
      parent = child;
    }
    a[parent] = base::move(x);
  };
  auto n = size_t(end - a);
  for (size_t i = n / 2; i > 0; --i) sift(i - 1, n);
  while (n > 1) {
    base::swap(a[0], a[--n]);
    sift(0, n);
  }
}

template <class T>
constexpr void sort(T* a, T* end) {
  base::sort(a, end, [](const T& x, const T& y) { return x < y; });
}

template <class A, class B, class Pred>
constexpr bool equal(A first, A end, B other, B last, Pred pred) {
  return end - first == last - other && base::equal(first, end, other, pred);
}

struct Place {
  void* address;
};

}  // namespace rexc::base

// The placement tag keeps this overload separate from <new>.
inline void* operator new(size_t, rexc::base::Place p) noexcept {
  return p.address;
}

namespace rexc::base {

template <class T, class... A>
constexpr T* construct(T* p, A&&... args) {
  if (__builtin_is_constant_evaluated()) {
    if constexpr (__is_assignable(T&, T)) {
      *p = T(static_cast<A&&>(args)...);
      return p;
    }
  }
  return ::new (Place{p}) T(static_cast<A&&>(args)...);
}

template <class T>
class Option {
  union {
    T item;
  };

  bool present = false;
  static constexpr bool trivial = __is_trivially_copyable(T);

 public:
  constexpr Option() noexcept {}

  constexpr Option(const T& v) : item(v), present(true) {}

  constexpr Option(T&& v) : item(base::move(v)), present(true) {}

  constexpr Option(const Option&)
    requires trivial
  = default;
  constexpr Option(Option&&)
    requires trivial
  = default;
  constexpr Option& operator=(const Option&)
    requires trivial
  = default;
  constexpr Option& operator=(Option&&)
    requires trivial
  = default;

  constexpr Option(const Option& v)
    requires(!trivial)
  {
    if (v) emplace(*v);
  }

  constexpr Option(Option&& v)
    requires(!trivial)
  {
    if (v) emplace(base::move(*v));
  }

  constexpr Option& operator=(const Option& v)
    requires(!trivial)
  {
    if (this != &v) {
      if (v)
        emplace(*v);
      else
        reset();
    }
    return *this;
  }

  constexpr Option& operator=(Option&& v)
    requires(!trivial)
  {
    if (this != &v) {
      if (v)
        emplace(base::move(*v));
      else
        reset();
    }
    return *this;
  }

  constexpr ~Option()
    requires trivial
  = default;

  constexpr ~Option()
    requires(!trivial)
  {
    reset();
  }

  friend constexpr bool operator==(const Option& a, const T& v) {
    return a.present && a.item == v;
  }

  constexpr bool has_value() const { return present; }

  constexpr explicit operator bool() const { return present; }

  constexpr const T& operator*() const { return item; }

  constexpr T& operator*() { return item; }

  constexpr const T* operator->() const { return &item; }

  constexpr T* operator->() { return &item; }

  constexpr T& value() {
    if (!present) __builtin_trap();
    return item;
  }

  constexpr const T& value() const {
    if (!present) __builtin_trap();
    return item;
  }

  constexpr T value_or(const T& other) const { return present ? item : other; }

  constexpr void reset() {
    if (present) {
      item.~T();
      present = false;
    }
  }

  template <class... A>
  constexpr T& emplace(A&&... args) {
    if constexpr (trivial) {
      if (__builtin_is_constant_evaluated()) {
        *this = Option(T(static_cast<A&&>(args)...));
        return item;
      }
    }
    reset();
    ::new (Place{&item}) T(static_cast<A&&>(args)...);
    present = true;
    return item;
  }
};
template <class T>
Option(T) -> Option<T>;

}  // namespace rexc::base
#ifdef NDEBUG
#define REXC_DETAIL_ASSERT(expr) ((void)0)
#else
#define REXC_DETAIL_ASSERT(expr) ((expr) ? (void)0 : __builtin_trap())
#endif

#pragma once
#include "view.hh"

#if defined(REXC_MALLOC) != defined(REXC_FREE)
#error "Define REXC_MALLOC and REXC_FREE together"
#endif

namespace rexc::base {

inline void* allocate_bytes(size_t size) {
#ifdef REXC_MALLOC
  return REXC_MALLOC(size);
#else
  return __builtin_malloc(size);
#endif
}

inline void free_bytes(void* p) {
#ifdef REXC_FREE
  REXC_FREE(p);
#else
  __builtin_free(p);
#endif
}

// Static compilation uses transient C++20 allocations. Runtime storage
// belongs to the C allocator, including over-aligned SIMD plans.
template <class T>
inline T* allocate(size_t count, bool required = true) {
  constexpr size_t padding =
      alignof(T) > alignof(void*) ? alignof(T) - 1 + sizeof(void*) : 0;
  if (count > (size_t(-1) - padding) / sizeof(T)) __builtin_trap();
  auto raw = allocate_bytes(count * sizeof(T) + padding);
  if (!raw) {
    if (required) __builtin_trap();
    return nullptr;
  }
  if constexpr (padding) {
    auto aligned = (reinterpret_cast<uintptr_t>(raw) + padding) &
                   ~uintptr_t(alignof(T) - 1);
    reinterpret_cast<void**>(aligned)[-1] = raw;
    return reinterpret_cast<T*>(aligned);
  }
  return static_cast<T*>(raw);
}

template <class T>
inline void deallocate(T* p) {
  if (!p) return;
  if constexpr (alignof(T) > alignof(void*)) {
    free_bytes(reinterpret_cast<void**>(p)[-1]);
  } else
    free_bytes(p);
}

// Until an object has finished construction, only the raw allocation
// needs cleanup. This also covers an exception from an internal builder.
template <class T>
struct StorageGuard {
  T* ptr;

  explicit StorageGuard(bool required = true) : ptr(allocate<T>(1, required)) {}

  StorageGuard(const StorageGuard&) = delete;
  StorageGuard& operator=(const StorageGuard&) = delete;

  ~StorageGuard() {
    if (ptr) deallocate(ptr);
  }

  T* release() { return base::exchange(ptr, nullptr); }
};

template <class T>
class Vec {
  T* ptr = nullptr;
  size_t len = 0, cap = 0;
  static constexpr bool simple = __is_trivially_copyable(T);

  constexpr void shrink(size_t n) {
    if constexpr (!simple) {
      if (!__builtin_is_constant_evaluated()) {
        while (len > n) ptr[--len].~T();
        return;
      }
    }
    len = n;
  }

  constexpr void release() {
    if (!ptr) return;
    if (__builtin_is_constant_evaluated()) {
      delete[] ptr;
      return;
    }
    shrink(0);
    base::deallocate(ptr);
  }

  constexpr void grow(size_t n) {
    if (n > cap) reserve(cap && n < cap * 2 ? cap * 2 : n);
  }

 public:
  using value_type = T;
  constexpr Vec() = default;

  constexpr explicit Vec(size_t n) { resize(n); }

  constexpr Vec(size_t n, const T& v) { assign(n, v); }

  constexpr Vec(const T* first, const T* last) { assign(first, last); }

  static constexpr Vec one(T v) {
    Vec a;
    a.push_back(base::move(v));
    return a;
  }

  constexpr Vec(const Vec& a) { assign(a.begin(), a.end()); }

  constexpr Vec(Vec&& a) noexcept { swap(a); }

  constexpr Vec& operator=(const Vec& a) {
    if (this != &a) assign(a.begin(), a.end());
    return *this;
  }

  constexpr Vec& operator=(Vec&& a) noexcept {
    if (this != &a) {
      Vec prev(base::move(a));
      swap(prev);
    }
    return *this;
  }

  constexpr ~Vec() { release(); }

  constexpr void swap(Vec& a) noexcept {
    base::swap(ptr, a.ptr);
    base::swap(cap, a.cap);
    base::swap(len, a.len);
  }

  constexpr T* data() { return ptr; }

  constexpr const T* data() const { return ptr; }

  constexpr T* begin() { return ptr; }

  constexpr T* end() { return ptr + len; }

  constexpr const T* begin() const { return ptr; }

  constexpr const T* end() const { return ptr + len; }

  constexpr T& operator[](size_t i) { return ptr[i]; }

  constexpr const T& operator[](size_t i) const { return ptr[i]; }

  constexpr T& front() { return ptr[0]; }

  constexpr const T& front() const { return ptr[0]; }

  constexpr T& back() { return ptr[len - 1]; }

  constexpr const T& back() const { return ptr[len - 1]; }

  constexpr size_t size() const { return len; }

  constexpr size_t capacity() const { return cap; }

  constexpr bool empty() const { return !len; }

  constexpr void reserve(size_t n) {
    if (n <= cap) return;
    if (__builtin_is_constant_evaluated()) {
      if constexpr (__is_constructible(T) && __is_assignable(T&, T)) {
        auto p = new T[n];
        for (size_t i = 0; i < len; ++i) p[i] = base::move(ptr[i]);
        delete[] ptr;
        ptr = p;
      } else
        __builtin_trap();
    } else {
      auto p = base::allocate<T>(n);
      if constexpr (simple) {
        if (len) __builtin_memcpy(p, ptr, len * sizeof(T));
      } else {
        for (size_t i = 0; i < len; ++i) {
          ::new (Place{p + i}) T(base::move(ptr[i]));
          ptr[i].~T();
        }
      }
      base::deallocate(ptr);
      ptr = p;
    }
    cap = n;
  }

  constexpr void pop_back() { shrink(len - 1); }

  constexpr void clear() { shrink(0); }

  constexpr void resize(size_t n) {
    if (n <= len) {
      shrink(n);
      return;
    }
    grow(n);
    for (; len < n; ++len) base::construct(ptr + len);
  }

  constexpr void resize(size_t n, T value) {
    if (n <= len) {
      shrink(n);
      return;
    }
    grow(n);
    for (; len < n; ++len) base::construct(ptr + len, value);
  }

  template <size_t N>
  constexpr Vec& operator=(const T (&v)[N]) {
    assign(v, v + N);
    return *this;
  }

  constexpr void assign(size_t n, T v) {
    clear();
    resize(n, v);
  }

  constexpr void assign(const T* first, const T* last) {
    clear();
    insert(end(), first, last);
  }

  constexpr void insert(T* where, const T* first, const T* last) {
    if (first == last) return;
    if (where != end()) __builtin_trap();
    auto n = size_t(last - first);
    if (n > size_t(-1) - len) __builtin_trap();
    grow(len + n);
    if constexpr (simple) {
      base::copy_n(first, n, ptr + len);
      len += n;
      return;
    }
    while (first != last) {
      base::construct(ptr + len, *first++);
      ++len;
    }
  }

  constexpr void erase(T* first, T* last) {
    if (last != end()) __builtin_trap();
    shrink(size_t(first - begin()));
  }

  // Check a known batch size once before emitting a run of elements.
  constexpr void reserve_extra(size_t n) {
    if (n > size_t(-1) - len) __builtin_trap();
    grow(len + n);
  }

  constexpr void push_reserved(T v) {
    REXC_DETAIL_ASSERT(len < cap);
    base::construct(ptr + len, base::move(v));
    ++len;
  }

  constexpr void push_back(T v) {
    if (len == cap) grow(len + 1);
    base::construct(ptr + len, base::move(v));
    ++len;
  }

  template <class... A>
  constexpr T& emplace_back(A&&... args) {
    if (len == cap) grow(len + 1);
    auto p = base::construct(ptr + len, static_cast<A&&>(args)...);
    ++len;
    return *p;
  }

  template <class C>
    requires requires(const C& c) {
      c.size();
      c.begin();
    }
  constexpr bool operator==(const C& other) const {
    return len == other.size() && base::equal(begin(), end(), other.begin());
  }
};

// Owned byte strings are append-only and never require a terminator.
// Keep short group names, keyword tokens and candidate markers inline.
class Text {
  static constexpr size_t local_size = 16;

  union Storage {
    char local[local_size]{};
    size_t capacity;
  } storage;

  char* heap = nullptr;
  size_t length = 0;

  size_t capacity() const { return heap ? storage.capacity : local_size; }

  char* writable() { return heap ? heap : storage.local; }

 public:
  Text() = default;

  Text(View v) { append(v); }

  Text(const char* s) : Text(View(s)) {}

  Text(const Text& src) : Text(View(src)) {}

  Text(Text&& src) noexcept
      : storage(src.storage),
        heap(base::exchange(src.heap, nullptr)),
        length(base::exchange(src.length, size_t(0))) {
    src.storage = Storage{};
  }

  ~Text() {
    if (heap) deallocate(heap);
  }

  Text& operator=(Text src) noexcept {
    base::swap(heap, src.heap);
    base::swap(length, src.length);
    base::swap(storage, src.storage);
    return *this;
  }

  bool empty() const { return !length; }

  size_t size() const { return length; }

  const char* data() const { return heap ? heap : storage.local; }

  const char* begin() const { return data(); }

  const char* end() const { return data() + length; }

  char operator[](size_t i) const { return data()[i]; }

  char front() const { return data()[0]; }

  void reserve(size_t n) {
    if (n <= capacity()) return;
    auto out = base::allocate<char>(n);
    if (length) __builtin_memcpy(out, data(), length);
    if (heap) deallocate(heap);
    heap = out;
    storage.capacity = n;
  }

  void push_back(char c) {
    if (length == capacity()) {
      if (length > size_t(-1) / 2) __builtin_trap();
      reserve(2 * length);
    }
    writable()[length++] = c;
  }

  void append(View v) {
    if (v.empty()) return;
    if (v.size() > size_t(-1) - length) __builtin_trap();
    size_t n = length + v.size();
    if (n > capacity()) {
      const auto cap = base::max(n, capacity() * 2);
      auto out = base::allocate<char>(cap);
      if (length) __builtin_memcpy(out, data(), length);
      __builtin_memcpy(out + length, v.data(), v.size());
      if (heap) deallocate(heap);
      heap = out;
      storage.capacity = cap;
    } else
      __builtin_memcpy(writable() + length, v.data(), v.size());
    length = n;
  }

  Text& operator+=(View v) {
    append(v);
    return *this;
  }

  Text& operator+=(char c) {
    push_back(c);
    return *this;
  }

  View substr(size_t pos, size_t n = View::npos) const {
    return View(*this).substr(pos, n);
  }

  size_t find(char c) const { return View(*this).find(c); }

  size_t find(View v) const { return View(*this).find(v); }

  bool starts_with(View v) const { return View(*this).starts_with(v); }

  template <class Stream>
    requires requires(Stream& out) { out.write("", 0); }
  friend Stream& operator<<(Stream& out, const Text& text) {
    return out << View(text);
  }
};

template <class T>
void destroy(T* p) {
  if (p) {
    p->~T();
    deallocate(const_cast<remove_const_t<T>*>(p));
  }
}

template <class T>
struct Object {
  using type = T;
  static constexpr bool array = false;
};

template <class T>
struct Object<T[]> {
  using type = T;
  static constexpr bool array = true;
};

template <class V>
class Box {
  using T = typename Object<V>::type;
  T* ptr = nullptr;

 public:
  constexpr Box() = default;

  constexpr Box(decltype(nullptr)) {}

  explicit Box(T* p) : ptr(p) {}

  Box(const Box&) = delete;

  Box(Box&& a) noexcept : ptr(a.release()) {}

  template <class U>
    requires(base::is_same_v<const U, V>)
  Box(Box<U>&& a) noexcept : ptr(a.release()) {}

  Box& operator=(Box a) noexcept {
    base::swap(ptr, a.ptr);
    return *this;
  }

  ~Box() {
    if constexpr (Object<V>::array) {
      static_assert(__is_trivially_copyable(T));
      deallocate(ptr);
    } else
      destroy(ptr);
  }

  T* get() const { return ptr; }

  T& operator*() const { return *ptr; }

  T* operator->() const { return ptr; }

  T& operator[](size_t i) const { return ptr[i]; }

  explicit operator bool() const { return ptr != nullptr; }

  bool operator==(decltype(nullptr)) const { return !ptr; }

  T* release() { return base::exchange(ptr, nullptr); }

  void reset() { *this = Box{}; }
};

template <class V>
Box<V> uninitialized(size_t n) {
  using T = typename Object<V>::type;
  static_assert(Object<V>::array);
  return Box<V>(allocate<T>(n));
}

template <class T, class... A>
Box<T> make_box(A&&... args) {
  if constexpr (Object<T>::array) {
    static_assert(sizeof...(args) == 1);
    size_t n = size_t(args...);
    using E = typename Object<T>::type;
    auto out = uninitialized<T>(n);
    for (size_t i = 0; i < n; ++i) ::new (Place{out.get() + i}) E();
    return out;
  } else {
    StorageGuard<T> storage;
    ::new (Place{storage.ptr}) T(static_cast<A&&>(args)...);
    return Box<T>(storage.release());
  }
}

template <class T>
Box<T> try_box() {
  StorageGuard<T> storage(false);
  if (storage.ptr) ::new (Place{storage.ptr}) T;
  return Box<T>(storage.release());
}

// A single allocation holds the object and the reference count. All
// published handles to a compiled program are read-only.
template <class T>
class Shared {
  struct Block {
    size_t refs = 1;
    T value;

    template <class... A>
    explicit Block(A&&... args) : value(static_cast<A&&>(args)...) {}
  };

  Block* block = nullptr;

 public:
  Shared() = default;

  template <class... A>
  static Shared make(A&&... args) {
    Shared s;
    StorageGuard<Block> storage;
    ::new (Place{storage.ptr}) Block(static_cast<A&&>(args)...);
    s.block = storage.release();
    return s;
  }

  Shared(const Shared& other) noexcept : block(other.block) {
    if (block) __atomic_fetch_add(&block->refs, 1, __ATOMIC_RELAXED);
  }

  Shared(Shared&& other) noexcept
      : block(base::exchange(other.block, nullptr)) {}

  Shared& operator=(Shared other) noexcept {
    base::swap(block, other.block);
    return *this;
  }

  ~Shared() {
    if (block && __atomic_fetch_sub(&block->refs, 1, __ATOMIC_ACQ_REL) == 1)
      destroy(block);
  }

  explicit operator bool() const { return block; }

  const T* get() const { return block ? &block->value : nullptr; }

  const T* operator->() const { return &block->value; }

  const T& operator*() const { return block->value; }

  void reset() { *this = Shared{}; }
};

}  // namespace rexc::base

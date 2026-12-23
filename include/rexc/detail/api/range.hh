#pragma once
#include "../base/util.hh"
#include "../compiler/program.hh"

namespace rexc::detail {

struct RangeEnd {};

// A null buffer is never a subject, including for a nullable pattern.
// search(text, start) retains its original meaning. Supply all three
// arguments for a counted subject, or use search({data, size}).
template <class Derived>
class BufferInput {
  constexpr const Derived& self() const {
    return static_cast<const Derived&>(*this);
  }

 public:
  // A pointer argument is a C string. Avoid reading through null even
  // when an empty match is possible. Braced views still bind to View.
  template <CString P>
  constexpr auto match(P p) const {
    return match(p, View(p).size());
  }

  template <CString P>
  constexpr auto prefix(P p) const {
    return prefix(p, View(p).size());
  }

  template <CString P>
  constexpr auto search(P p, size_t start = 0) const {
    return search(p, View(p).size(), start);
  }

  template <CString P>
  constexpr auto find_all(P p) const {
    return find_all(p, View(p).size());
  }

  template <CString P>
  constexpr bool test(P p) const {
    return p != nullptr && self().test(View(p));
  }

  template <CString P>
  constexpr bool contains(P p) const {
    return p != nullptr && self().contains(View(p));
  }

  template <CString P>
  constexpr bool operator()(P p) const {
    return test(p);
  }

  constexpr auto match(const char* data, size_t size) const {
    using M = decltype(self().match(View{}));
    return data ? self().match(View{data, size}) : M{};
  }

  constexpr auto prefix(const char* data, size_t size) const {
    using M = decltype(self().prefix(View{}));
    return data ? self().prefix(View{data, size}) : M{};
  }

  constexpr auto search(const char* data, size_t size, size_t start) const {
    using M = decltype(self().search(View{}, start));
    return data ? self().search(View{data, size}, start) : M{};
  }

  constexpr auto find_all(const char* data, size_t size) const {
    using R = decltype(self().find_all(View{}));
    return data ? self().find_all(View{data, size}) : R{};
  }

  constexpr bool test(const char* data, size_t size) const {
    return data && self().test(View{data, size});
  }

  constexpr bool contains(const char* data, size_t size) const {
    return data && self().contains(View{data, size});
  }

  constexpr bool operator()(const char* data, size_t size) const {
    return test(data, size);
  }
};

// A bounded scanner returns false when it needs the ordinary iterator.
// Discard partial totals on fallback. Nullable matches need next_offset()
// and must never re-enter this loop at the same position.
inline base::Option<size_t> count_nonempty(View text, size_t minimum,
                                           auto search) {
  size_t total = 0, pos = 0;
  while (pos < text.size() && text.size() - pos >= minimum) {
    Capture hit;
    if (!search(pos, hit)) return {};
    if (!hit) break;
    if (hit->empty()) return {};
    pos = match_end(text, *hit);
    ++total;
  }
  return total;
}

// A complete scanner returns an absent capture and never needs a
// lookahead budget. Share the progress checks with bounded scanners.
inline base::Option<size_t> count_spans(View text, size_t minimum, auto scan) {
  return count_nonempty(text, minimum, [&](size_t pos, Capture& hit) {
    hit = scan(pos);
    return true;
  });
}

// Adjacent copies of a verified, fixed-width match have the same endpoint
// relative to their start. This requires context-free predicates (no
// assertions). Compare whole runs, doubling only after a successful check.
inline size_t count_fixed(View text, size_t minimum, auto search) {
  size_t pos = 0, total = 0;
  while (pos < text.size() && text.size() - pos >= minimum) {
    auto hit = search(pos);
    if (!hit) break;
    pos = match_end(text, *hit);
    ++total;
    const size_t width = hit->size();
    size_t bytes = width, copies = 1;
    while (text.size() - pos >= width) {
      // A final partial batch can still consist of whole copies. Compare
      // only complete matches against the already verified prefix.
      if (text.size() - pos < bytes) {
        copies = (text.size() - pos) / width;
        bytes = copies * width;
      }
      if (__builtin_memcmp(hit->data(), text.data() + pos, bytes)) break;
      total += copies;
      pos += bytes;
      copies *= 2;
      bytes *= 2;
    }
  }
  return total;
}

template <class Regex>
struct RangeCursor {};

template <class Regex>
struct Range {
 private:
  friend Regex;
  friend class BufferInput<Regex>;
  constexpr Range() = default;

  constexpr Range(const Regex& re, View s) : text(s), regex(re) {}

  // A resolved nonempty singleton needs no expression lifetime. With
  // no regex, an empty view always means there are no matches.
  constexpr explicit Range(View single) : text(single) {}

  static constexpr bool resolved = requires { Regex::singleton(View{}); };
  View text;
  base::Option<Regex> regex;

 public:
  struct Iterator {
    using value_type = decltype(regex->match(text));
    using difference_type = ptrdiff_t;

   private:
    friend struct Range;

    const Range* range;
    [[no_unique_address]] RangeCursor<Regex> cursor{};
    base::Option<value_type> current;

    // Construct the first match in its final storage, even when the
    // engine needs to initialize a cursor before returning the match.
    struct First {
      const Range* range;
      RangeCursor<Regex>& cursor;

      constexpr operator value_type() const { return range->first(cursor); }
    };

    constexpr explicit Iterator(const Range* r) : range(r) {
      if (r->regex || (resolved && !r->text.empty()))
        current.emplace(First{r, cursor});
    }

   public:
    constexpr const value_type& operator*() const { return *current; }

    constexpr bool operator==(RangeEnd) const { return !current || !*current; }

    [[gnu::always_inline]] constexpr Iterator& operator++() {
      if constexpr (requires { cursor.drain(current); })
        if (cursor.drain(current)) return *this;
      auto pos = next_offset(range->text, current->view());
      if (pos == View::npos || (resolved && !range->regex))
        current.reset();
      else
        range->advance(*current, pos, cursor);
      return *this;
    }

    constexpr void operator++(int) { ++*this; }
  };

 private:
  [[gnu::always_inline]] constexpr auto first(RangeCursor<Regex>& cursor) const {
    if constexpr (resolved)
      if (!regex) return Regex::singleton(text);
    if constexpr (requires { regex->first(text, cursor); })
      return regex->first(text, cursor);
    else
      return regex->search(text);
  }

  constexpr void advance(typename Iterator::value_type& m, size_t start,
                         RangeCursor<Regex>& cursor) const {
    if constexpr (requires { regex->advance(text, start, m, cursor); })
      regex->advance(text, start, m, cursor);
    else
      m = regex->search(text, start);
  }

 public:
  [[gnu::always_inline]] constexpr Iterator begin() const {
    return Iterator(this);
  }

  [[nodiscard, gnu::always_inline]] constexpr size_t count() const {
    if (!regex) return resolved && !text.empty();
    if constexpr (requires { regex->bulk_count(text); })
      if (auto n = regex->bulk_count(text)) return *n;
    return count_remaining();
  }

 private:
  // Keep iterator and capture scratch out of the resolved and bulk paths.
#if defined(__GNUC__) && !defined(__clang__)
  [[gnu::noinline]]
#else
  [[gnu::always_inline]]
#endif
  constexpr size_t count_remaining() const {
    size_t total = 0;
    for (auto it = begin(); it != end(); ++it) {
      if constexpr (requires { it.cursor.remaining; })
        if (it.cursor.remaining) return total + it.cursor.remaining;
      ++total;
    }
    return total;
  }

 public:
  constexpr RangeEnd end() const { return {}; }
};

}  // namespace rexc::detail

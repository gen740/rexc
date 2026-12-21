#pragma once
#include <cstring>
#include <iterator>
#include <optional>

#include "../compiler/program.hh"

namespace rexc::detail {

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

// A bounded scanner returns false when it needs the ordinary iterator.
// Discard partial totals on fallback. Nullable matches need next_offset()
// and must never re-enter this loop at the same position.
inline std::optional<size_t> count_nonempty(View text, size_t minimum,
                                            auto search) {
  size_t total = 0, pos = 0;
  while (pos < text.size() && text.size() - pos >= minimum) {
    std::optional<View> hit;
    if (!search(pos, hit)) return {};
    if (!hit) break;
    if (hit->empty()) return {};
    pos = match_end(text, *hit);
    ++total;
  }
  return total;
}

// A complete scanner reports absence with nullopt and never needs a
// lookahead budget. Share the progress checks with bounded scanners.
inline std::optional<size_t> count_spans(View text, size_t minimum, auto scan) {
  return count_nonempty(text, minimum,
                        [&](size_t pos, std::optional<View>& hit) {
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
      if (std::memcmp(hit->data(), text.data() + pos, bytes)) break;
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
  constexpr Range() = default;

  constexpr Range(const Regex& re, View s) : text(s), regex(re) {}

  // A resolved nonempty singleton needs no expression lifetime. With
  // no regex, an empty view always means there are no matches.
  constexpr explicit Range(View single) : text(single) {}

  static constexpr bool resolved = requires { Regex::singleton(View{}); };
  View text;
  std::optional<Regex> regex;

 public:
  struct Iterator {
    using value_type = decltype(regex->match(text));
    using difference_type = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;

   private:
    friend struct Range;

    const Range* range;
    [[no_unique_address]] RangeCursor<Regex> cursor{};
    std::optional<value_type> current;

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

    constexpr bool operator==(std::default_sentinel_t) const {
      return !current || !*current;
    }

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
  constexpr std::default_sentinel_t end() const { return {}; }
};

}  // namespace rexc::detail

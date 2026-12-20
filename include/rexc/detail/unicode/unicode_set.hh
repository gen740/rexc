#pragma once
#include <cstring>
#include <mutex>
#include <span>
#include <type_traits>

#include "unicode_data.hh"
#include "utf8_lower.hh"

namespace rexc::unicode::impl {

using detail::Compiler;
using detail::View;
using std::size_t;
using Spans = std::span<const Interval>;

// Sorted Unicode intervals allow the same disjoint-exit proof as for bytes.
constexpr bool disjoint(Spans a, Spans b) {
  while (!a.empty() && !b.empty()) {
    if (a.front().hi < b.front().lo)
      a = a.subspan(1);
    else if (b.front().hi < a.front().lo)
      b = b.subspan(1);
    else
      return false;
  }
  return true;
}

// Interned predicates can share the same storage. Other normalized
// predicates can be compared in blocks when intervals have no padding.
constexpr bool same_ranges(Spans a, Spans b) {
  if (a.size() != b.size()) return false;
  if (a.empty() || a.data() == b.data()) return true;
  if (!std::is_constant_evaluated() &&
      std::has_unique_object_representations_v<Interval>)
    return std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
  return std::equal(a.begin(), a.end(), b.begin(), [](Interval x, Interval y) {
    return x.lo == y.lo && x.hi == y.hi;
  });
}

constexpr bool contains(Spans spans, int c) {
  if (std::is_constant_evaluated()) {
    auto data = spans.data();
    size_t lo = 0, hi = spans.size();
    while (lo < hi) {
      auto mid = lo + (hi - lo) / 2;
      if (data[mid].hi < c)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo < spans.size() && data[lo].lo <= c;
  }
  auto it = std::lower_bound(spans.begin(), spans.end(), c,
                             [](Interval a, int x) { return a.hi < x; });
  return it != spans.end() && it->lo <= c;
}

constexpr const Property* lookup_property(View name, size_t pos) {
  if (name == "math") name = "Math";
  for (View prefix : {"sc=", "Script=", "gc=", "General_Category="})
    if (name.starts_with(prefix)) {
      name.remove_prefix(prefix.size());
      break;
    }
  auto it = std::lower_bound(std::begin(properties), std::end(properties), name,
                             [](Property p, View v) { return p.name < v; });
  if (it == std::end(properties) || it->name != name)
    throw Error{pos, "unknown Unicode property"};

  return it;
}

constexpr std::vector<Interval> decode_property(const Property* it) {
  std::vector<Interval> result;
  result.reserve(it->count);
  for (int i = 0; i < it->count; i += page_size) {
    auto data = packed + pages[it->start + i / page_size];
    auto read = [&] {
      int value = 0;
      for (int shift = 0;; shift += 7) {
        auto byte = static_cast<unsigned char>(*data++);
        value |= (byte & 127) << shift;
        if (byte < 128) return value;
      }
    };
    int next = 0;
    for (int j = 0; j < std::min(page_size, it->count - i); ++j) {
      int lo = next + read(), hi = lo + read();
      result.push_back({lo, hi});
      next = hi + 1;
    }
  }
  return result;
}

// Intervals stay sorted and disjoint after each operation. Case folding
// closes the positive set before negation, including many-to-one mappings.
struct Set {
  std::vector<Interval> spans;
  detail::Bits ascii;
  bool raw = false;
  bool interned = false;

  constexpr void add(int a, int b) {
    if (a <= b) spans.push_back({a, b});
  }

  constexpr void append(Spans s) {
    if (spans.size() > 65536 || s.size() > 65536 - spans.size())
      throw Error{0, "Unicode class too large"};
    spans.insert(spans.end(), s.begin(), s.end());
  }

  constexpr void normalize() {
    std::sort(spans.begin(), spans.end(),
              [](Interval a, Interval b) { return a.lo < b.lo; });
    size_t n = 0;
    for (auto i : spans) {
      if (!n || spans[n - 1].hi + 1 < i.lo)
        spans[n++] = i;
      else
        spans[n - 1].hi = std::max(spans[n - 1].hi, i.hi);
    }
    spans.resize(n);
  }

  constexpr void invert() {
    Set other;
    other.spans.reserve(spans.size() + 1);
    int start = 0;
    for (auto i : spans) {
      other.add(start, i.lo - 1);
      start = i.hi + 1;
    }
    other.add(start, 0x10ffff);
    spans.swap(other.spans);
  }

  // Emit maximal ASCII runs in order, including runs across bit 63.
  constexpr void assign_ascii(const detail::Bits& bits) {
    spans.clear();
    for (int base : {0, 64}) {
      auto w = bits.words[base / 64];
      while (w) {
        int lo = std::countr_zero(w);
        int end = lo + std::countr_one(w >> lo);
        if (lo == 0 && !spans.empty() && spans.back().hi == base - 1)
          spans.back().hi = base + end - 1;
        else
          add(base + lo, base + end - 1);
        if (end == 64) break;
        w &= ~std::uint64_t{0} << end;
      }
    }
  }

  constexpr void intersect(const Set& other) {
    Set common;
    common.spans.reserve(std::min(spans.size(), other.spans.size()));
    for (size_t a = 0, b = 0; a < spans.size() && b < other.spans.size();) {
      auto x = spans[a], y = other.spans[b];
      common.add(std::max(x.lo, y.lo), std::min(x.hi, y.hi));
      if (x.hi < y.hi)
        ++a;
      else
        ++b;
    }
    spans.swap(common.spans);
  }

  static constexpr auto ascii_folds = [] {
    std::array<Fold, std::size(folds)> items{};
    size_t n = 0;
    for (auto f : folds)
      if (f.from >= 128 && f.to < 128) items[n++] = f;
    return std::pair{items, n};
  }();

  static constexpr auto reverse_folds = [] {
    std::array<Fold, std::size(folds)> a{};
    for (size_t i = 0; i < a.size(); ++i) a[i] = {folds[i].to, folds[i].from};
    std::sort(a.begin(), a.end(),
              [](auto x, auto y) { return x.from < y.from; });
    return a;
  }();

  // A literal has a single canonical representative. Read its whole
  // simple-fold equivalence class without allocating intermediate sets.
  constexpr void folded_literal(int scalar) {
    auto less = [](Fold f, int c) { return f.from < c; };
    auto it = std::lower_bound(std::begin(folds), std::end(folds), scalar, less);
    int key = it != std::end(folds) && it->from == scalar ? it->to : scalar;
    auto first =
        std::lower_bound(reverse_folds.begin(), reverse_folds.end(), key, less);
    auto last = first;
    while (last != reverse_folds.end() && last->from == key) ++last;
    spans.reserve(1 + size_t(last - first));
    add(key, key);
    for (; first != last; ++first) add(first->to, first->to);
    if (spans.size() > 1) normalize();
  }

  constexpr void fold() {
    // Simple case folding maps each scalar to a canonical member.
    // Index both directions so small classes only inspect their own
    // mappings. All tables are derived from the same generated UCD.
    if (spans.empty()) return;
    if (spans.back().hi < 128) {
      detail::Bits mask;
      for (auto r : spans) mask.range(r.lo, r.hi);
      auto letters = (mask.words[1] | (mask.words[1] >> 32)) & 0x07fffffeu;
      if (!letters) return;
      mask.words[1] |= letters | (letters << 32);
      assign_ascii(mask);
      for (size_t i = 0; i < ascii_folds.second; ++i) {
        auto f = ascii_folds.first[i];
        if (mask.has(f.to)) add(f.from, f.from);
      }
      normalize();
      return;
    }
    // An ASCII complement that already includes every cased ASCII
    // letter covers the full fold relation (including Kelvin and long s).
    if (spans.back().hi == 0x10ffff && spans.back().lo <= 128 &&
        contains(spans, 'A') && contains(spans, 'a')) {
      bool closed = true;
      int last = 0;
      for (auto r : spans) {
        if (last < r.lo &&
            ((last <= 'Z' && r.lo > 'A') || (last <= 'z' && r.lo > 'a'))) {
          closed = false;
          break;
        }
        last = r.hi + 1;
      }
      if (closed) return;
    }
    for (auto map :
         {std::span<const Fold>(folds), std::span<const Fold>(reverse_folds)}) {
      Set more;
      auto it = map.begin();
      // Nearby fold targets often belong to the same Unicode range.
      Interval hit{-1, -1};
      for (auto r : spans) {
        if (it == map.end()) break;
        if (it->from < r.lo)
          it = std::lower_bound(it, map.end(), r.lo,
                                [](auto f, int c) { return f.from < c; });
        for (; it != map.end() && it->from <= r.hi; ++it) {
          int target = it->to;
          if (hit.lo <= target && target <= hit.hi) continue;
          auto found =
              std::lower_bound(spans.begin(), spans.end(), target,
                               [](Interval a, int x) { return a.hi < x; });
          if (found != spans.end() && found->lo <= target)
            hit = *found;
          else
            more.add(target, target);
        }
      }
      if (!more.spans.empty()) {
        append(more.spans);
        normalize();
      }
    }
  }

  constexpr bool has(int c) const {
    return c >= 0 && (c < 128 ? ascii.has(c) : contains(spans, c));
  }

  size_t run_start(View s, size_t floor, size_t end) const {
    while (end > floor) {
      auto [start, c] = utf8::impl::previous(s, end, floor);
      if (!has(c)) break;
      end = start;
    }
    return end;
  }

  size_t run_end(View s, size_t start) const {
    while (start < s.size()) {
      auto next = start;
      if (!has(utf8::impl::scalar(s, next))) break;
      start = next;
    }
    return start;
  }
};

// Cache only transformations of the fixed UCD catalog, never user classes.
// A negative property is the complement of the case-closed positive set.
constexpr Set make_property(const Property* it, bool fold, bool negate) {
  Set result;
  result.spans = decode_property(it);
  if (fold) result.fold();
  if (negate) result.invert();
  return result;
}

inline const std::vector<Interval>& property(View name, size_t pos,
                                             bool fold = false,
                                             bool negate = false) {
  auto it = lookup_property(name, pos);

  struct Decoded {
    std::once_flag once;
    std::vector<Interval> ranges;
  };

  static Decoded catalog[4][std::size(properties)];
  auto& page = catalog[2 * fold + negate][it - std::begin(properties)];
  std::call_once(page.once,
                 [&] { page.ranges = make_property(it, fold, negate).spans; });
  return page.ranges;
}

// Uniform pages share the empty or full bitmap. Only partially occupied
// pages need their own 256 bits, even for properties covering many planes.
struct ScalarIndex {
  std::vector<std::uint16_t> pages;
  std::vector<detail::Bits> bits;

  void build(Spans spans, bool bounded = false) {
    if (spans.empty() || spans.back().hi < 128) return;
    pages.resize((spans.back().hi >> 8) + 1);
    // Reserve eight contiguous pages for direct two-byte lookups.
    bits.resize(bounded ? 10 : 2);
    bits[1].invert();
    for (auto r : spans) {
      for (int i = r.lo >> 8; i <= r.hi >> 8; ++i) {
        int lo = std::max(0, r.lo - (i << 8)),
            hi = std::min(255, r.hi - (i << 8));
        auto& page = pages[i];
        if (lo == 0 && hi == 255)
          page = 1;
        else {
          if (!page) {
            page = std::uint16_t(bits.size());
            bits.emplace_back();
          }
          bits[page].range(lo, hi);
        }
      }
    }
    if (bounded)
      for (size_t i = 0; i < std::min<size_t>(8, pages.size()); ++i)
        bits[2 + i] = bits[pages[i]];
  }

  bool has(unsigned c) const {
    auto page = c >> 8;
    return page < pages.size() && bits[pages[page]].has(c & 255);
  }
};

inline bool word(int c) {
  if (c < 128) return c >= 0 && detail::word(c);
  static const auto table = [] {
    ScalarIndex index;
    index.build(property("word", 0));
    return index;
  }();
  return table.has(c);
}

struct Alphabet {
  std::vector<Set> sets;
  bool mixed = false;

  constexpr int raw_class(Compiler& c) {
    c.check(c.peek() == '[' || c.peek() == '.', "expected raw byte class");
    mixed = true;
    Set s;
    s.ascii = c.byte_set();
    s.raw = true;
    sets.push_back(std::move(s));
    return int(sets.size() - 1);
  }

  static constexpr int literal(Compiler& c) {
    c.check(c.peek() != -1, "expected scalar");
    if (c.peek() != '\\') {
      int v = utf8::impl::scalar(c.pattern, c.pos);
      c.check(v >= 0, "invalid UTF-8 pattern");
      return v;
    }
    auto tail = c.pattern.substr(c.pos);
    if (tail.starts_with("\\u{") || tail.starts_with("\\x{")) {
      c.pos += 3;
      int value = 0;
      size_t start = c.pos;
      while (c.peek() != '}') {
        int h = c.peek();
        if (h >= 'A' && h <= 'F') h += 32;
        c.check(detail::digit(h) || (h >= 'a' && h <= 'f'),
                "invalid scalar escape");
        value = value * 16 + (detail::digit(h) ? h - '0' : h - 'a' + 10);
        c.check(value <= 0x10ffff, "scalar out of range");
        ++c.pos;
      }
      c.check(c.pos != start && (value < 0xd800 || value > 0xdfff),
              "invalid scalar");
      ++c.pos;
      return value;
    }
    c.check(tail.size() >= 2 && static_cast<unsigned char>(tail[1]) < 128,
            "unsupported escape");
    detail::Bits unused;
    int value = c.character(unused);
    c.check(value >= 0, "invalid range endpoint");
    return value;
  }

  static constexpr void space(Compiler& c) {
    if (!c.extended) return;
    while (c.peek() != -1 &&
           View(" \n\r\t\v\f").find(c.pattern[c.pos]) != View::npos)
      ++c.pos;
  }

  static constexpr bool escape(Compiler& c, Set& s, bool standalone = false) {
    auto tail = c.pattern.substr(c.pos);
    if (tail.size() < 2 || tail[0] != '\\') return false;
    char k = tail[1];
    if (View("pPdswDSW").find(k) == View::npos) return false;
    c.pos += 2;
    View name;
    bool negate = k >= 'A' && k <= 'Z';
    if (k == 'p' || k == 'P') {
      if (c.take('{')) {
        size_t end = c.pattern.find('}', c.pos);
        c.check(end != View::npos, "unclosed property");
        name = c.pattern.substr(c.pos, end - c.pos);
        c.pos = end + 1;
      } else {
        c.check(c.peek() != -1, "missing property");
        name = c.pattern.substr(c.pos++, 1);
      }
    } else
      name = (k == 'd' || k == 'D')   ? "Nd"
             : (k == 's' || k == 'S') ? "White_Space"
                                      : "word";
    // Brackets fold the entire union. Negative terms still need to
    // fold before inversion. Digits and whitespace have no case pairs.
    bool fold = c.insensitive && (standalone || negate) &&
                View("dDsS").find(k) == View::npos;
    if (std::is_constant_evaluated()) {
      auto values = make_property(lookup_property(name, c.pos), fold, negate);
      if (s.spans.empty())
        s.spans = std::move(values.spans);
      else
        s.append(values.spans);
    } else {
      s.append(property(name, c.pos, fold, negate));
    }
    return true;
  }

  static constexpr Set bracket(Compiler& c) {
    bool negate = c.take('^');
    Set result;
    bool first = true;
    for (;;) {
      auto operation = c.pos;
      Set part;
      bool subtract = false;
      if (!first) {
        subtract = c.peek() == '-';
        c.pos += 2;
      }
      size_t terms = 0;
      View last;
      for (;;) {
        space(c);
        c.check(c.peek() != -1, "unclosed Unicode class");
        auto rest = c.pattern.substr(c.pos);
        if (terms && (c.peek() == ']' || rest.starts_with("&&") ||
                      rest.starts_with("--")))
          break;
        ++terms;
        auto start = c.pos;
        if (rest.starts_with("[:")) {
          bool inverse = rest.starts_with("[:^");
          if (inverse) ++c.pos;
          detail::Bits bits;
          c.named_class(bits);
          Set posix;
          posix.assign_ascii(bits);
          if (inverse) {
            if (c.insensitive) posix.fold();
            posix.invert();
          }
          if (part.spans.empty())
            part.spans = std::move(posix.spans);
          else
            part.append(posix.spans);
        } else if (rest.starts_with("\\p") && !last.empty() &&
                   rest.starts_with(last)) {
          // An identical property term adds no members to this union.
          // Skip long runs in blocks, always ending on a whole term.
          --terms;
          size_t block = last.size();
          c.pos += block;
          while (c.pattern.size() - c.pos >= block &&
                 c.pattern.compare(c.pos, block, c.pattern, c.pos - block,
                                   block) == 0) {
            c.pos += block;
            block *= 2;
          }
          continue;
        } else if (escape(c, part)) {
          last = c.pattern.substr(start, c.pos - start);
          continue;
        } else {
          int a = literal(c), b = a;
          if (c.peek() == '-' && c.pos + 1 < c.pattern.size() &&
              c.pattern[c.pos + 1] != ']' && c.pattern[c.pos + 1] != '-') {
            ++c.pos;
            b = literal(c);
            c.check(b >= a, "invalid Unicode range");
          }
          part.add(a, b);
        }
        last = {};
      }
      // A single term is already an ordered interval list.
      if (terms > 1) part.normalize();
      if (c.insensitive) part.fold();
      if (first)
        result = std::move(part);
      else {
        if (subtract) part.invert();
        result.intersect(part);
        // Set subtraction and intersection are idempotent. Skip only
        // whole duplicate operands, including the identical operator.
        auto term = c.pattern.substr(operation, c.pos - operation);
        while (c.pattern.substr(c.pos).starts_with(term)) {
          auto rest = c.pattern.substr(c.pos + term.size());
          if (!rest.starts_with("]") && !rest.starts_with("--") &&
              !rest.starts_with("&&"))
            break;
          c.pos += term.size();
        }
      }
      first = false;
      if (c.take(']')) break;
    }
    if (negate) result.invert();
    return result;
  }

  constexpr int unite_all(const std::vector<detail::Node>& tree, int root) {
    using detail::Op;
    auto n = tree[root];
    if (tree[n.a].op == Op::byte && tree[n.b].op == Op::byte)
      return unite(tree[n.a].a, tree[n.b].a);
    std::vector<int> todo{root}, ids;
    size_t total = 0;
    while (!todo.empty()) {
      auto t = tree[todo.back()];
      todo.pop_back();
      if (t.op == Op::alt) {
        todo.push_back(t.a);
        todo.push_back(t.b);
        continue;
      }
      if (t.op != Op::byte || sets[t.a].raw) return -1;
      total += sets[t.a].spans.size();
      if (total > 65536) return -1;
      ids.push_back(t.a);
    }
    ids.front() = writable(ids.front());
    auto& x = sets[ids.front()];
    x.spans.reserve(total);
    for (size_t i = 1; i < ids.size(); ++i) {
      const auto& y = sets[ids[i]];
      x.append(y.spans);
      for (int j = 0; j < 2; ++j) x.ascii.words[j] |= y.ascii.words[j];
    }
    x.normalize();
    return ids.front();
  }

  // Interned atoms may also occur outside this choice, including in
  // branches that have not yet been parsed. Only merge into a private set.
  constexpr int writable(int id) {
    if (!sets[id].interned) return id;
    auto copy = sets[id];
    copy.interned = false;
    sets.push_back(std::move(copy));
    return int(sets.size() - 1);
  }

  // Two untagged scalar branches with the same continuation can
  // share one transition. Raw byte atoms have different input widths.
  constexpr int unite(int a, int b) {
    if (sets[a].raw || sets[b].raw ||
        sets[a].spans.size() + sets[b].spans.size() > 65536)
      return -1;
    a = writable(a);
    auto& x = sets[a];
    // Both operands are normalized. Merge and coalesce in one pass,
    // avoiding a sort of interleaved Unicode property ranges.
    const auto& y = sets[b].spans;
    std::vector<Interval> merged;
    merged.reserve(x.spans.size() + y.size());
    size_t i = 0, j = 0;
    while (i < x.spans.size() || j < y.size()) {
      auto next =
          j == y.size() || (i < x.spans.size() && x.spans[i].lo <= y[j].lo)
              ? x.spans[i++]
              : y[j++];
      if (merged.empty() || merged.back().hi + 1 < next.lo)
        merged.push_back(next);
      else
        merged.back().hi = std::max(merged.back().hi, next.hi);
    }
    x.spans.swap(merged);
    for (int i = 0; i < 2; ++i) x.ascii.words[i] |= sets[b].ascii.words[i];
    return a;
  }

  constexpr int operator()(Compiler& c) {
    c.check(View("*+?{}").find(char(c.peek())) == View::npos,
            "unexpected quantifier");
    Set s;
    if (c.take('['))
      s = bracket(c);
    else if (c.take('.')) {
      if (!c.dot_all) s.add(10, 10);
      s.invert();
    } else if (!escape(c, s, true)) {
      int v = literal(c);
      if (c.insensitive && v >= 128)
        s.folded_literal(v);
      else {
        s.add(v, v);
        if (c.insensitive) s.fold();
      }
    }
    for (auto r : s.spans) {
      if (r.lo >= 128) break;
      s.ascii.range(r.lo, std::min(r.hi, 127));
    }
    sets.push_back(std::move(s));
    return int(sets.size() - 1);
  }
};

}  // namespace rexc::unicode::impl

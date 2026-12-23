#pragma once
#include "../base/util.hh"
#include "../compiler/static_plan.hh"
#include "../scan/branch_filter.hh"
#include "../scan/choice_window.hh"
#include "../scan/edge_scan.hh"
#include "../scan/keywords.hh"
#include "../scan/required.hh"
#include "../scan/word_runs.hh"

namespace rexc::detail {

template <auto P>
inline constexpr Keywords::Frozen frozen_keywords{
    program<P>, [](int id) { return program<P>.sets[id]; }};

// An exact repetition of one predicate needs a run counter, independent
// of the expanded graph size. Only accept absolute anchors at the edges.
struct UniformRepeat {
  int id = -1;
  size_t width = 0;
  bool begin = false, end = false;

  constexpr explicit UniformRepeat(const auto& p) {
    if (p.names.size() != 1) return;
    int pc = p.entry;
    if (p.code[pc].op == Op::begin && !p.code[pc].a) {
      begin = true;
      pc = p.code[pc].b;
    }
    auto first = p.code[pc];
    if (first.op != Op::byte) return;
    while (p.code[pc].op == Op::byte && p.code[pc].a == first.a) {
      ++width;
      pc = p.code[pc].b;
    }
    if (p.code[pc].op == Op::end && !p.code[pc].a) {
      end = true;
      pc = p.code[pc].b;
    }
    if (!pc && (!end || begin)) id = first.a;
  }

  constexpr Capture bytes(View s, size_t pos, Mode mode, const Bits& set,
                          [[maybe_unused]] const ClassRun& table) const {
    if (pos > s.size() || s.size() - pos < width || (begin && pos)) return {};
    const bool single = begin || mode != Mode::search;
    if ((end || mode == Mode::full) && s.size() != width) return {};
    size_t count = 0;
    while (pos < s.size()) {
      if (s.size() - pos < width - count) break;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
      if (!__builtin_is_constant_evaluated() && width - count >= 32 &&
          table.vector_test(s.substr(pos, 32))) {
        pos += 32;
        count += 32;
        if (count == width) return s.substr(pos - width, width);
        continue;
      }
#endif
      if (set.has(static_cast<unsigned char>(s[pos++])))
        ++count;
      else {
        if (single) break;
        count = 0;
      }
      if (count == width) return s.substr(pos - width, width);
    }
    return {};
  }
};

// An end anchor fixes every byte after the leading greedy loop. Once the
// suffix is verified, walking left through the loop gives the earliest start.
struct EndSuffix {
  int set = -1;
  size_t width = 0;

  constexpr explicit EndSuffix(const auto& p) {
    if (p.names.size() != 1) return;
    auto loop = p.code[p.entry];
    if (loop.op != Op::alt) return;
    auto body = p.code[loop.a];
    if (body.op != Op::byte || body.b != p.entry) return;
    int pc = loop.b;
    while (p.code[pc].op == Op::byte) {
      ++width;
      pc = p.code[pc].b;
    }
    auto end = p.code[pc];
    if (end.op == Op::end && !end.a && !end.b) set = body.a;
  }

  constexpr void search(const auto& p, View text, size_t start,
                        Capture* out) const {
    if (start > text.size() || text.size() - start < width) return;
    size_t pos = text.size() - width;
    int pc = p.code[p.entry].b;
    for (size_t i = pos; i < text.size(); ++i) {
      auto n = p.code[pc];
      if (!p.sets[n.a].has(static_cast<unsigned char>(text[i]))) return;
      pc = n.b;
    }
    while (pos > start &&
           p.sets[set].has(static_cast<unsigned char>(text[pos - 1])))
      --pos;
    out[0] = text.substr(pos);
  }
};

// Index large literal choices by initial byte. The list for each byte
// preserves source priority. A branch can capture its entire word or
// finish with a greedy run, but nothing may fail after such a run.
template <auto P>
struct WordIndex {
  static constexpr auto& p = program<P>;

  struct Item {
    unsigned short offset, length, group, next;
    bool left, right, repeat;
  };

  unsigned short first[256]{};
  Item items[p.code.size()]{};
  char bytes[p.code.size()]{};
  size_t count = 0, used = 0;

  constexpr bool collect(int pc) {
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && collect(n.a) && collect(n.b);
    if (count + 1 >= p.code.size()) return false;
    auto& item = items[++count];
    auto take = [&](Op op) {
      if (p.code[pc].op != op) return false;
      pc = p.code[pc].b;
      return true;
    };
    item.left = take(Op::boundary);
    if (p.code[pc].op == Op::save) {
      auto tag = p.code[pc].a;
      if (tag & 1) return false;
      item.group = tag / 2;
      pc = p.code[pc].b;
    }
    item.offset = used;
    while (p.code[pc].op == Op::byte) {
      Interval r(p.sets[p.code[pc].a]);
      if (r.hi != r.lo || used == p.code.size()) return false;
      bytes[used++] = char(r.lo);
      pc = p.code[pc].b;
    }
    item.length = used - item.offset;
    if (!item.length) return false;
    if (p.code[pc].op == Op::alt) {
      auto body = p.code[p.code[pc].a];
      if (body.op != Op::byte || body.b != pc) return false;
      Interval r(p.sets[body.a]);
      if (r.hi != r.lo || char(r.lo) != bytes[used - 1]) return false;
      item.repeat = true;
      pc = p.code[pc].b;
    }
    if (item.group && (p.code[pc].a != 2 * item.group + 1 || !take(Op::save)))
      return false;
    if (!item.repeat) item.right = take(Op::boundary);
    return pc == 0;
  }

  consteval WordIndex() {
    if (p.code[p.entry].op != Op::alt || !collect(p.entry)) {
      count = 0;
      return;
    }
    for (auto i = count; i; --i) {
      auto& item = items[i];
      auto& head = first[static_cast<unsigned char>(bytes[item.offset])];
      item.next = head;
      head = i;
    }
  }

  void search(View s, size_t start, Capture* out) const {
    auto boundary = [&](size_t pos) {
      return (pos && word((unsigned char)s[pos - 1])) !=
             (pos < s.size() && word((unsigned char)s[pos]));
    };
    for (size_t i = start; i < s.size(); ++i) {
      for (auto k = first[static_cast<unsigned char>(s[i])]; k;
           k = items[k].next) {
        auto& item = items[k];
        if (item.length > s.size() - i || (item.left && !boundary(i))) continue;
        if (item.length > 1 &&
            __builtin_memcmp(s.data() + i + 1, bytes + item.offset + 1,
                             item.length - 1))
          continue;
        auto end = i + item.length;
        if (item.right && !boundary(end)) continue;
        if (item.repeat)
          while (end < s.size() && s[end] == s[end - 1]) ++end;
        out[0] = s.substr(i, end - i);
        if (item.group) out[item.group] = out[0];
        return;
      }
    }
  }
};

template <auto P>
inline constexpr WordIndex<P> word_index{};

// Greedy class tails can be checked independently of a fixed leading
// literal when both ends are anchored. A leading class may precede it.
struct AnchoredTail {
  int first = -1, loop = -1;
  char text[64]{};
  size_t size = 0;

  constexpr explicit AnchoredTail(const auto& p) {
    auto n = p.code[p.entry];
    if (p.names.size() != 1 || n.op != Op::begin || n.a) return;
    n = p.code[n.b];
    while (n.op == Op::byte) {
      Interval r(p.sets[n.a]);
      if (r.lo == r.hi && size < sizeof(text))
        text[size++] = char(r.lo);
      else if (!size && first < 0)
        first = n.a;
      else
        return;
      n = p.code[n.b];
    }
    if (!size || n.op != Op::alt) return;
    auto body = p.code[n.a], end = p.code[n.b];
    if (body.op == Op::byte && p.code[body.b].op == Op::alt &&
        p.code[body.b].a == n.a && p.code[body.b].b == n.b &&
        end.op == Op::end && !end.a && !end.b)
      loop = body.a;
  }

  bool accepts(const auto& p, View s) const {
    if (s.size() < size + (first >= 0)) return false;
    if (first >= 0) {
      if (!p.sets[first].has(static_cast<unsigned char>(s.front())))
        return false;
      s.remove_prefix(1);
    }
    if (__builtin_memcmp(s.data(), text, size)) return false;
    for (size_t i = size; i < s.size(); ++i)
      if (!p.sets[loop].has(static_cast<unsigned char>(s[i]))) return false;
    return true;
  }
};

// Alternatives of fixed runs over one common class. Map each available
// run length to the earliest eligible branch, including its capture.
struct RunChoices {
  struct Result {
    unsigned short length, group;
  };

  Result by_length[limit + 1]{};
  int set = -1;
  size_t maximum = 0;

  constexpr bool add(const auto& p, int pc) {
    auto n = p.code[pc];
    if (n.op == Op::alt)
      return n.a < pc && n.b < pc && add(p, n.a) && add(p, n.b);
    int group = 0;
    if (n.op == Op::save && !(n.a & 1)) {
      group = n.a / 2;
      n = p.code[n.b];
    }
    unsigned length = 0;
    while (n.op == Op::byte) {
      if (set < 0) set = n.a;
      if (p.sets[n.a] != p.sets[set] || ++length > limit) return false;
      n = p.code[n.b];
    }
    if (group && n.op == Op::save && n.a == 2 * group + 1)
      n = p.code[n.b];
    else if (group)
      return false;
    if (n.op != Op::accept || !length) return false;
    for (size_t i = length; i <= limit; ++i) {
      if (by_length[i].length) break;
      by_length[i] = {static_cast<unsigned short>(length),
                      static_cast<unsigned short>(group)};
    }
    maximum = base::max(maximum, size_t(length));
    return true;
  }

  constexpr explicit RunChoices(const auto& p) {
    if (p.code[p.entry].op != Op::alt || !add(p, p.entry)) maximum = 0;
  }

  void search(const auto& p, View s, size_t start, Capture* out) const {
    auto& members = p.sets[set];
    while (start < s.size()) {
      size_t length = 0;
      while (length < maximum && length < s.size() - start &&
             members.has(static_cast<unsigned char>(s[start + length])))
        ++length;
      auto result = by_length[length];
      if (result.length) {
        out[0] = s.substr(start, result.length);
        if (result.group) out[result.group] = out[0];
        return;
      }
      start += length;
      if (start < s.size()) ++start;
    }
  }
};

struct DualPrefix {
  TripleKeys keys;

  constexpr explicit DualPrefix(const auto& p) {
    auto n = p.code[p.entry];
    keys.ready = n.op == Op::alt && keys.add(p, n.a, 0) && keys.add(p, n.b, 1);
  }

  size_t next(const auto&, View text, size_t start) const {
    return keys.next(text, start);
  }
};

}  // namespace rexc::detail

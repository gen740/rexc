#pragma once
#include "scalar_words.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Sorted Unicode intervals allow the same disjoint-exit proof as for bytes.
inline bool disjoint(Spans a, Spans b) {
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

// A start-anchored chain has no competing starts. Each greedy loop must
// either end the chain or have a mandatory, disjoint successor. Assertions
// after a loop could require giving a character back, so reject them.
struct ScalarChain {
  static bool supports(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    auto head = p.code[p.entry];
    if (a.mixed || a.sets.size() > detail::limit || head.op != Op::begin ||
        head.a || p.names.size() < 2 || p.names.size() > 9 ||
        p.code.size() > detail::limit)
      return false;
    for (int pc = head.b; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte || n.op == Op::save || n.op == Op::boundary ||
          n.op == Op::end)
        continue;
      if (n.op != Op::alt) return false;
      auto body = p.code[n.a];
      if (body.op != Op::byte || body.b != pc) return false;
      int next = n.b;
      while (p.code[next].op == Op::save) next = p.code[next].b;
      if (!next) continue;
      auto exit = p.code[next];
      if (exit.op != Op::byte ||
          !disjoint(a.sets[body.a].spans, a.sets[exit.a].spans))
        return false;
    }
    return true;
  }

  // Two-byte UTF-8 sequences cover the first 2,048 scalar values.
  // Use a compact bitmap there, retaining interval lookup for the rest.
  using Page = std::array<std::uint64_t, 32>;
  std::vector<Page> pages;

  // Each action describes either a tag/assertion or a required
  // run followed by an optional greedy loop over the same predicate.
  struct Action {
    detail::Op op;
    int id, literal = -1;
    unsigned minimum = 0;
    bool loop = false;
  };

  std::vector<Action> actions;
  std::uint64_t excluded = 0;

  // The first eight bytes of eight mandatory scalars cannot contain
  // an excluded ASCII byte, including inside a multibyte encoding.
  bool rejects_prefix(View s) const {
    if (!excluded || s.size() < 8) return false;
    std::uint64_t v;
    std::memcpy(&v, s.data(), 8);
    v ^= excluded;
    return (v - 0x0101010101010101ULL) & ~v & 0x8080808080808080ULL;
  }

  ScalarChain(const detail::Program& p, const Alphabet& a)
      : pages(a.sets.size()) {
    using detail::Op;
    for (int pc = p.code[p.entry].b; pc;) {
      auto n = p.code[pc];
      if (n.op != Op::byte && n.op != Op::alt) {
        actions.push_back({n.op, n.a});
        pc = n.b;
        continue;
      }
      int id = n.op == Op::alt ? p.code[n.a].a : n.a;
      Action run{Op::byte, id};
      auto& spans = a.sets[id].spans;
      if (spans.size() == 1 && spans.front().lo == spans.front().hi &&
          spans.front().hi < 128)
        run.literal = spans.front().lo;
      while (p.code[pc].op == Op::byte && p.code[pc].a == id) {
        ++run.minimum;
        pc = p.code[pc].b;
      }
      if (p.code[pc].op == Op::alt && p.code[p.code[pc].a].a == id) {
        run.loop = true;
        pc = p.code[pc].b;
      }
      actions.push_back(run);
    }
    for (auto action : actions) {
      if (action.op == Op::save) continue;
      if (action.op == Op::byte && action.minimum >= 8) {
        for (unsigned c : {' ', '\t', ',', ';', ':', '/'})
          if (!a.sets[action.id].ascii.has(c)) {
            excluded = c * 0x0101010101010101ULL;
            break;
          }
      }
      break;
    }
    for (size_t i = 0; i < pages.size(); ++i) {
      auto& page = pages[i];
      for (auto span : a.sets[i].spans) {
        if (span.lo >= 2048) break;
        int last = std::min(span.hi, 2047);
        for (int j = span.lo / 64; j <= last / 64; ++j) {
          int lo = std::max(0, span.lo - j * 64);
          int hi = std::min(63, last - j * 64);
          page[j] |=
              (~std::uint64_t(0) << lo) & (~std::uint64_t(0) >> (63 - hi));
        }
      }
    }
  }

  static int read(View s, size_t& pos) {
    auto c = static_cast<unsigned char>(s[pos]);
    if (c < 128) {
      ++pos;
      return c;
    }
    if (c >= 194 && c < 224 && pos + 1 < s.size()) {
      unsigned b = static_cast<unsigned char>(s[pos + 1]);
      if ((b & 192) == 128) {
        pos += 2;
        return ((c & 31) << 6) | (b & 63);
      }
    }
    return utf8::impl::scalar(s, pos);
  }

  bool match(const Alphabet& a, View s, bool full, detail::Capture* out) const {
    using detail::Op;
    size_t pos = 0, begin[9]{};
    int left = -1;
    for (auto& action : actions) {
      if (action.op == Op::save) {
        if (!out) continue;
        auto i = action.id / 2;
        if (action.id & 1)
          out[i] = s.substr(begin[i], pos - begin[i]);
        else
          begin[i] = pos;
      } else if (action.op == Op::end) {
        if (pos != s.size() && (!action.id || s[pos] != '\n')) return false;
      } else if (action.op == Op::boundary) {
        auto next = pos;
        int right = pos < s.size() ? read(s, next) : -1;
        if (ScalarWords::member(left) == ScalarWords::member(right))
          return false;
      } else {
        bool loop = action.loop;
        int id = action.id;
        unsigned required = action.minimum;
        if (action.literal >= 0) {
          size_t first = pos;
          while (pos < s.size() && (loop || pos - first < required) &&
                 s[pos] == action.literal)
            ++pos;
          if (pos - first < required) return false;
          if (pos != first) left = action.literal;
          continue;
        }
        const auto& page = pages[id];
        do {
          if (pos == s.size()) {
            if (required) return false;
            break;
          }
          size_t next = pos;
          int c = read(s, next);
          bool accepts = c >= 0 && (c < 2048 ? (page[c / 64] >> (c % 64)) & 1
                                             : a.sets[id].has(c));
          if (!accepts) {
            if (required) return false;
            break;
          }
          pos = next;
          left = c;
          if (required) --required;
          // Stay in the two-byte loop for adjacent UTF-8 pages whose
          // continuation bytes all satisfy the predicate.
          if (loop && !required && c >= 128 && c < 2048 &&
              page[c >> 6] == ~std::uint64_t(0) &&
              page[(c >> 6) ^ 1] == ~std::uint64_t(0)) {
            unsigned lead = 192 + ((c >> 6) & ~1);
            while (s.size() - pos >= 2) {
              unsigned x = static_cast<unsigned char>(s[pos]),
                       y = static_cast<unsigned char>(s[pos + 1]);
              if (x - lead > 1 || (y & 192) != 128) break;
              left = (x - 192) * 64 + (y & 63);
              pos += 2;
            }
          }
        } while (loop || required);
      }
    }
    if (full && pos != s.size()) return false;
    if (out) out[0] = s.substr(0, pos);
    return true;
  }
};

}  // namespace rexc::unicode::impl

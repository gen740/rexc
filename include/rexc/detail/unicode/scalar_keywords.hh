#pragma once
#include "../base/storage.hh"
#include "../scan/keywords.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// Two captured non-word runs surrounding a dictionary of whole words.
// No token can overlap either run. The dictionary selects the first
// token, then each delimiter is extended greedily up to the search edge.
struct KeywordPadding {
  int entry = -1, exit = 0, before = -1, after = -1;

  static constexpr KeywordPadding inspect(const auto& p, bool mixed,
                                          auto nonword) {
    using detail::Op;
    if (mixed || p.names.size() != 3 || p.code.size() < 16) return {};
    auto run = [&](int& pc, int tag) {
      auto open = p.code[pc];
      if (open.op != Op::save || open.a != tag) return -1;
      auto split = p.code[open.b];
      if (split.op != Op::alt) return -1;
      auto body = p.code[split.a], close = p.code[split.b];
      if (body.op != Op::byte || body.b != open.b || close.op != Op::save ||
          close.a != tag + 1 || !nonword(body.a))
        return -1;
      pc = close.b;
      return body.a;
    };
    int entry = p.entry;
    int before = run(entry, 2);
    if (before < 0 || p.code[entry].op != Op::boundary) return {};
    int exit = 0;
    for (size_t i = 1; i < p.code.size(); ++i)
      if (p.code[i].op == Op::save && p.code[i].a == 4) {
        if (exit) return {};
        exit = int(i);
      }
    int end = exit;
    int after = run(end, 4);
    if (after < 0 || end) return {};
    return {entry, exit, before, after};
  }

  constexpr void extend(View text, size_t floor, detail::Capture* out,
                        auto accepts) const {
    auto start = size_t(out[0]->data() - text.data()),
         end = start + out[0]->size();
    auto left = start, right = end;
    while (left > floor) {
      auto [pos, c] = utf8::impl::previous(text, left, floor);
      if (!accepts(before, c)) break;
      left = pos;
    }
    while (right < text.size()) {
      auto pos = right;
      if (!accepts(after, utf8::impl::scalar(text, pos))) break;
      right = pos;
    }
    out[0] = text.substr(left, right - left);
    out[1] = text.substr(left, start - left);
    out[2] = text.substr(end, right - end);
  }
};

struct PaddedKeywords {
  KeywordPadding padding;
  base::Box<detail::Keywords> words;

  bool build(const detail::Program& p, const Alphabet& a) {
    padding = KeywordPadding::inspect(p, a.mixed, [&](int id) {
      return disjoint(a.sets[id].spans, word_ranges);
    });
    if (padding.entry < 0) return false;
    words = detail::Keywords::build(
        p,
        [&](int id) {
          const auto& set = a.sets[id];
          if (!set.spans.empty() && set.spans.back().hi >= 128)
            return detail::Bits{};
          return set.ascii;
        },
        padding.entry, padding.exit);
    return bool(words);
  }

  bool search(const Alphabet& a, View text, size_t start, detail::Capture* out,
              auto boundary) const {
    size_t ignored;
    out[0] = words->search(text, start, ignored, boundary);
    if (!out[0]) return false;
    padding.extend(text, start, out,
                   [&](int id, int c) { return a.sets[id].has(c); });
    return true;
  }
};

}  // namespace rexc::unicode::impl

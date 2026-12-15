#pragma once
#include "../scan/keywords.hh"
#include "scalar_chain.hh"

namespace rexc::unicode::impl {

// Two captured non-word runs surrounding a dictionary of whole words.
// No token can overlap either run. The dictionary selects the first
// token, then each delimiter is extended greedily up to the search edge.
struct PaddedKeywords {
  int before = -1, after = -1;
  std::unique_ptr<detail::Keywords> words;

  bool build(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    if (a.mixed || p.names.size() != 3 || p.code.size() < 16) return false;
    auto run = [&](int& pc, int tag) {
      auto open = p.code[pc];
      if (open.op != Op::save || open.a != tag) return -1;
      auto split = p.code[open.b];
      if (split.op != Op::alt) return -1;
      auto body = p.code[split.a], close = p.code[split.b];
      if (body.op != Op::byte || body.b != open.b || close.op != Op::save ||
          close.a != tag + 1 ||
          !disjoint(a.sets[body.a].spans, property("word", 0)))
        return -1;
      pc = close.b;
      return body.a;
    };
    int entry = p.entry;
    before = run(entry, 2);
    if (before < 0 || p.code[entry].op != Op::boundary) return false;
    int exit = 0;
    for (size_t i = 1; i < p.code.size(); ++i)
      if (p.code[i].op == Op::save && p.code[i].a == 4) {
        if (exit) return false;
        exit = int(i);
      }
    int end = exit;
    after = run(end, 4);
    if (after < 0 || end) return false;
    // Both tag pairs must surround the entire dictionary. No path
    // may avoid the closing boundary and the second captured run.
    auto inner = p;
    inner.entry = entry;
    for (int i = entry; i > exit; --i) {
      auto& n = inner.code[i];
      if (n.b == exit && n.op == Op::boundary)
        n.b = 0;
      else if (n.b <= exit || (n.op == Op::alt && n.a <= exit))
        return false;
    }
    words = detail::Keywords::build(inner, [&](int id) {
      const auto& set = a.sets[id];
      if (!set.spans.empty() && set.spans.back().hi >= 128)
        return detail::Bits{};
      return set.ascii;
    });
    return bool(words);
  }

  bool search(const Alphabet& a, View text, size_t start, detail::Capture* out,
              auto boundary) const {
    size_t ignored;
    auto token = words->search(text, start, ignored, boundary);
    if (!token) return false;
    auto begin = size_t(token->data() - text.data()),
         end = begin + token->size();
    size_t left = begin, right = end;
    while (left > start) {
      size_t at = left - 1;
      while (at > start && left - at < 4 && (text[at] & 0xc0) == 0x80) --at;
      size_t next = at;
      int c = utf8::impl::scalar(text.substr(0, left), next);
      if (next != left || !a.sets[before].has(c)) break;
      left = at;
    }
    while (right < text.size()) {
      size_t next = right;
      int c = utf8::impl::scalar(text, next);
      if (!a.sets[after].has(c)) break;
      right = next;
    }
    out[0] = text.substr(left, right - left);
    out[1] = text.substr(left, begin - left);
    out[2] = text.substr(end, right - end);
    return true;
  }
};

}  // namespace rexc::unicode::impl

#pragma once
#include "../base/storage.hh"
#include "../compiler/routes.hh"
#include "../scan/dictionary.hh"
#include "count_dfa.hh"
#include "history.hh"
#include "run.hh"
#include "threads.hh"

namespace rexc::detail {

// Programs too large for byte-sized PCs use a worklist. Each instruction
// enters the closure once per input position. A saved tag restoration and a
// deferred alternative each occupy one pair of words on the explicit stack.
struct LargePlan : ThreadMachine {
  mutable CountDfa counter;
  base::Box<Entry> entry;
  base::Box<Dictionary> dictionary;
  base::Box<History> history;

  explicit LargePlan(base::Box<Dictionary> d) : dictionary(base::move(d)) {}

  base::Text literal;
  base::Vec<size_t> failure;

  explicit LargePlan(const Program& p, bool seed = true) {
    if (History::supports(p)) history = base::make_box<History>(p);
    if (seed && !history && !p.straight && p.code.size() > limit) {
      auto cache = base::make_box<Entry>();
      if (cache->build(p)) entry = base::move(cache);
    }
    if (!p.straight || p.names.size() != 1) return;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op != Op::byte) return;
      Interval r(p.sets[n.a]);
      if (r.lo != r.hi) return;
      literal.push_back(char(r.lo));
    }
    index();
  }

  explicit LargePlan(View bytes) : literal(bytes) { index(); }

  void index() {
    failure.resize(literal.size());
    for (size_t i = 1, j = 0; i < literal.size(); ++i) {
      while (j && literal[i] != literal[j]) j = failure[j - 1];
      failure[i] = j += (literal[i] == literal[j]);
    }
  }

  template <class Trace = IgnoreRoute>
  void run(const Program& p, View text, Mode mode, size_t pos, Capture* out,
           base::Vec<size_t>& scratch, Trace trace = {}) const {
    if (pos > text.size()) return;
    if (dictionary) {
      trace("dictionary");
      out[0] = dictionary->run(text, mode, pos);
      return;
    }
    if (history) {
      trace("history");
      if (mode == Mode::full) {
        if (history->full(text)) out[0] = text;
      } else {
        auto hit = history->scan(text, pos, mode == Mode::search);
        if (!hit.empty()) out[0] = hit;
      }
      return;
    }
    if (!failure.empty()) {
      trace("literal KMP");
      if (mode != Mode::search) {
        if (text.starts_with(literal) &&
            (mode != Mode::full || text.size() == literal.size()))
          out[0] = text.substr(0, literal.size());
        return;
      }
      for (size_t j = 0; pos < text.size(); ++pos) {
        while (j && text[pos] != literal[j]) j = failure[j - 1];
        j += text[pos] == literal[j];
        if (j == literal.size()) {
          out[0] = text.substr(pos + 1 - j, j);
          return;
        }
      }
      return;
    }
    if (p.straight && p.names.size() <= Names::compact) {
      trace("straight");
      straight_match(p, text, mode, pos, out, {});
      return;
    }
    if (entry && mode == Mode::search && text.size() - pos <= 256) {
      trace("entry probe");
      if (entry->probe(p, text, pos, out)) return;
    }
    trace("Thompson NFA");
    threads(p, text, mode, pos, out, scratch, Bytes{p}, entry.get());
  }

  using Bytes = ByteCursor<Program, View>;
};

}  // namespace rexc::detail

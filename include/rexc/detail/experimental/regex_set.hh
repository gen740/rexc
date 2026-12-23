#pragma once
#include "../base/storage.hh"
#include "../compiler/compiler.hh"
#include "../engine/lazy_rows.hh"
#include "set_prefix.hh"

namespace rexc::experimental {

// A byte-mode set for one worker. Each accept instruction owns an ID.
// Captures and alternation priority cannot suppress another expression.
class RegexSet : private detail::LazyRows {
  using List = base::Vec<Id>;
  using Op = detail::Op;
  using View = detail::View;
  static constexpr Id begin = 1, line = 2, word = 4;
  static constexpr int eof = 256;
  base::Vec<detail::Node> code;
  base::Vec<detail::Bits> sets;
  List entries, pending, next, hits;
  base::Vec<unsigned> seen;
  unsigned stamp = 0;
  Id contexts = 0;
  int width = 0;
  base::Array<unsigned char, 256> classes{};
  Dfa rows;

  struct Report {
    Row dest;
    unsigned start, length;
  };

  base::Vec<Report> reports;
  List outputs;
  base::Vec<uint64_t> found;
  Row initial = 0;
  base::Array<Row, 8> empty{};
  Row last_empty = 0;

  impl::PackedLiterals packed;
  impl::SetPrefix prefix;

  void append(View pattern) {
    detail::Compiler compiler{pattern, true};
    compiler.parse();
    const auto& p = compiler.p;
    if (code.size() + p.code.size() > UINT16_MAX)
      ::rexc::detail::invalid(
          {0, "combined program exceeds 65535 instructions"});
    int base = int(code.size());
    for (auto n : p.code) {
      // Each ID is reported only once. An unconditional empty exit
      // proves a hit immediately. No longer continuation of the same
      // expression can add a distinct ID, even for a greedy repeat.
      auto accepts = [&](int pc) {
        return base + pc < int(code.size()) && code[base + pc].op == Op::accept;
      };
      if ((n.op == Op::save && accepts(n.b)) ||
          ((n.op == Op::alt || n.op == Op::lazy) &&
           (accepts(n.a) || accepts(n.b))))
        n = {Op::accept};
      switch (n.op) {
        case Op::accept:
          n.a = int(entries.size());
          break;
        case Op::alt:
        case Op::lazy:
          n.a += base;
          break;
        case Op::byte:
          n.a += int(sets.size());
          break;
        case Op::begin:
          contexts |= begin;
          if (n.a) contexts |= line;
          break;
        case Op::end:
          if (n.a) contexts |= line;
          break;
        case Op::boundary:
          contexts |= word;
          break;
        case Op::save:
          break;
        default:
          ::rexc::detail::invalid({0, "unsupported set operation"});
      }
      n.b += base;
      code.push_back(n);
    }
    sets.insert(sets.end(), p.sets.begin(), p.sets.end());
    entries.push_back(Id(base + p.entry));
  }

  // The first key word records left context. Resolve assertions with
  // the current byte before consuming it, including a final EOF step.
  void step(const List& active, int c) {
    if (!++stamp) {
      base::fill(seen.begin(), seen.end(), 0);
      ++stamp;
    }
    bool right = detail::word(c);
    next.assign(1, Id(contexts & (right ? word : c == '\n' ? line : 0)));
    hits.clear();
    pending.assign(active.begin() + 1, active.end());
    pending.insert(pending.end(), entries.begin(), entries.end());
    while (!pending.empty()) {
      Id pc = pending.back();
      pending.pop_back();
      if (seen[pc] == stamp) continue;
      seen[pc] = stamp;
      auto n = code[pc];
      switch (n.op) {
        case Op::accept:
          hits.push_back(Id(n.a));
          continue;
        case Op::byte:
          if (c != eof && sets[n.a].has(c)) {
            if (code[n.b].op == Op::accept)
              hits.push_back(Id(code[n.b].a));
            else
              next.push_back(Id(n.b));
          }
          continue;
        case Op::alt:
        case Op::lazy:
          pending.push_back(Id(n.a));
          break;
        case Op::begin:
          if (!(active[0] & begin) && !(n.a && (active[0] & line))) continue;
          break;
        case Op::end:
          if (c != eof && !(n.a && c == '\n')) continue;
          break;
        case Op::boundary:
          if (bool(active[0] & word) == right) continue;
          break;
        default:
          break;  // save
      }
      pending.push_back(Id(n.b));
    }
  }

  Row fill(Row state, Row cell, int c) {
    step(*rows.states[state / width], c);
    if (outputs.size() + hits.size() > (1u << 20)) return 0;
    base::sort(next.begin() + 1, next.end());
    next.erase(base::unique(next.begin() + 1, next.end()), next.end());
    Row dest = rows.intern(next, width) & offset;
    if (!dest) return 0;
    if (!hits.empty()) {
      reports.push_back({dest, unsigned(outputs.size()), unsigned(hits.size())});
      outputs.insert(outputs.end(), hits.begin(), hits.end());
      dest = accept | Row(reports.size() - 1);
    }
    return rows.edges[cell] = dest;
  }

 public:
  explicit RegexSet(const auto& patterns) {
    for (auto pattern : patterns) append(pattern);
    impl::SetGraph graph{code, sets, entries, contexts};
    if (packed.build(graph)) return;
    seen.resize(code.size());
    found.resize((base::size(patterns) + 63) / 64);
    prefix.build(graph);
    if (contexts & line) sets.emplace_back().set('\n');
    width =
        1 + detail::partition_bytes(classes, sets, 256, contexts & word, 256);
    // Empty rows come first. After a skip, restore the exact assertion
    // context from the byte immediately before the candidate.
    for (Id key : base::Array{Id(0), begin, line, word}) {
      next.assign(1, Id(contexts & key));
      auto state = rows.intern(next, width) & offset;
      empty[key] = state;
      last_empty = base::max(last_empty, state);
    }
    initial = empty[begin];
  }

  RegexSet(const RegexSet&) = delete;
  RegexSet& operator=(const RegexSet&) = delete;
  RegexSet(RegexSet&&) = default;
  RegexSet& operator=(RegexSet&&) = default;

  // Return each matching index once in input order, including duplicates.
  base::Vec<size_t> matches(View text) {
    if (!packed.tokens.empty()) return packed.matches(text);
    base::fill(found.begin(), found.end(), 0);
    size_t total = 0;
    auto record = [&](base::Span<const Id> ids) {
      for (auto id : ids) {
        auto& block = found[id / 64];
        auto bit = uint64_t{1} << (id % 64);
        total += !(block & bit);
        block |= bit;
      }
    };
    Row state = initial;
    List uncached;
    for (size_t pos = 0; total < entries.size(); ++pos) {
      if (state && state <= last_empty && prefix.enabled()) {
        pos = prefix.next(text, pos);
        if (pos == View::npos) break;
        if (contexts && pos) {
          auto left = static_cast<unsigned char>(text[pos - 1]);
          state = empty[detail::word(left) ? word : left == '\n' ? line : 0];
        }
      }
      int c = pos < text.size() ? static_cast<unsigned char>(text[pos]) : eof;
      if (state) {
        Row cell = state + (c == eof ? width - 1 : classes[c]);
        Row edge = rows.edges[cell];
        if (!edge) edge = fill(state, cell, c);
        if (edge & accept) {
          auto report = reports[edge & offset];
          record(base::Span(outputs).subspan(report.start, report.length));
          edge = report.dest;
        }
        state = edge;
      } else
        step(uncached, c);
      if (!state) {
        // Cache full. Carry exactly the pending instructions into a
        // Thompson simulation, without replaying the consumed prefix.
        record(hits);
        uncached.swap(next);
      }
      if (c == eof) break;
    }
    base::Vec<size_t> result;
    result.reserve(total);
    for (size_t i = 0; i < found.size(); ++i)
      for (auto bits = found[i]; bits; bits &= bits - 1)
        result.push_back(i * 64 + base::countr_zero(bits));
    return result;
  }
};

}  // namespace rexc::experimental

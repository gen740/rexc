#pragma once
#include "jit_kernel.hh"
#include "../engine/sequence.hh"

namespace rexc::detail {

// Deterministic tagged chains. Each variable-length loop must have a
// disjoint exit. Tags are written directly at the transition boundary.
struct Tagged {
  Kernel k;
  unsigned char tables[4096]{};
  size_t tags[2 * Names::compact]{};

  bool build(const Program& p, bool prefix = false, bool anchored = false) {
    if (!k.code.empty() || p.names.size() == 0 ||
        p.names.size() > std::size(tags) / 2 || p.code.empty() ||
        p.code.size() > limit)
      return false;
    if (anchored) {
      // Every tag must be on the main chain. Branch bodies can only
      // consume one byte and cannot bypass a tag or the final anchor.
      if (prefix || p.code[p.entry].op != Op::begin || p.code[p.entry].a)
        return false;
      bool saved[2 * Names::compact]{};
      int pc = p.code[p.entry].b;
      while (pc && p.code[pc].op != Op::end) {
        auto n = p.code[pc];
        if (n.op == Op::save) {
          if (!valid_tag(n.a, p.names.size())) return false;
          saved[n.a] = true;
        } else if (n.op == Op::alt || n.op == Op::lazy) {
          auto child = p.code[n.a];
          if (child.op != Op::byte || (child.b != pc && child.b != n.b))
            return false;
          int tail = n.b;
          while (p.code[tail].op == Op::save) tail = p.code[tail].b;
          auto next = p.code[tail];
          if (next.op != Op::end &&
              (next.op != Op::byte ||
               !Candidate::disjoint(p.sets[child.a], p.sets[next.a])))
            return false;
        } else if (n.op != Op::byte)
          return false;
        pc = n.b;
      }
      if (!pc || p.code[pc].b || p.code[pc].a) return false;
      for (size_t i = 2; i < 2 * p.names.size(); ++i)
        if (!saved[i]) return false;
    } else {
      Sequence plan(p);
      if (!plan.valid || plan.end_run.length) return false;
    }
    // Literal and negated-literal predicates use immediate operands.
    // Only more complex classes consume a table slot.
    int sets[16];
    int used = 0;
    std::vector<size_t> failures;
    k.begin();
    k.save(0);
    unsigned checked = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (anchored && (n.op == Op::begin || n.op == Op::end)) continue;
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size())) return false;
        k.save(n.a, anchored ? std::size(tags) : inline_tags);
        continue;
      }
      bool loop = n.op == Op::alt || n.op == Op::lazy;
      if (loop) {
        n = p.code[n.a];
        // A disjoint optional byte needs no back edge.
      }
      if (n.op != Op::byte) return false;
      Interval set(p.sets[n.a]);
      // Hoist the length check across consecutive mandatory bytes.
      size_t empty = 0;
      if (loop)
        empty = k.end_check();
      else {
        if (!checked) {
          for (int i = pc; p.code[i].op == Op::byte; i = p.code[i].b) ++checked;
          failures.push_back(checked == 1 ? k.end_check() : k.need(checked));
        }
        --checked;
      }
      auto top = k.code.size();
      auto inverse = p.sets[n.a];
      inverse.invert();
      Interval excluded(inverse);
      auto invert = excluded.lo == excluded.hi;
      int table = 0;
      int literal = invert ? excluded.lo : set.lo == set.hi ? set.lo : -1;
      if (literal < 0) {
        while (table < used && sets[table] != n.a) ++table;
        if (table == used) {
          if (size_t(used) >= std::size(sets)) return false;
          sets[used++] = n.a;
          for (int b = 0; b < 256; ++b)
            tables[256 * table + b] = p.sets[n.a].has(b);
        }
      }
      auto condition = k.predicate(table, literal);
      auto mismatch = k.branch(invert ? Kernel::equal : condition);
      k.increment();
      if (loop) {
        if (n.b == pc) k.repeat(top);
        k.patch(empty, k.code.size());
        k.patch(mismatch, k.code.size());
      } else {
        failures.push_back(mismatch);
      }
    }
    if (prefix) {
      k.save(1);
      k.finish(1);
    }
    auto complete = prefix ? 0 : k.end_check();
    for (auto offset : failures) k.patch(offset, k.code.size());
    // A failed search attempt reports how many bytes it consumed so the
    // caller can bound work across overlapping candidates.
    if (prefix) k.save(1);
    k.finish(0);
    if (!prefix) {
      k.patch(complete, k.code.size());
      k.save(1);
      k.finish(1);
    }
    return k.publish();
  }

  bool match(View s) { return k(s, tables, tags); }
};

}  // namespace rexc::detail

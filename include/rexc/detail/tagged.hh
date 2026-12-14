#pragma once
#include "jit_kernel.hh"
#include "sequence.hh"

namespace rexc::detail {

// Deterministic tagged chains. Each variable-length loop must have a
// disjoint exit. Tags are written directly at the transition boundary.
struct Tagged {
  Kernel k;
  unsigned char tables[4096]{};
  size_t tags[inline_tags]{};

  bool build(const Program& p, bool prefix = false) {
    if (!k.code.empty() || p.names.size() == 0 ||
        p.names.size() > std::size(tags) / 2 || p.code.empty() ||
        p.code.size() > limit)
      return false;
    Sequence plan(p);
    if (!plan.valid || plan.end_run.length) return false;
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
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size())) return false;
        k.save(n.a);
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

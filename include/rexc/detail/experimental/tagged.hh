#pragma once
#include "../sequence.hh"
#include "kernel.hh"

namespace rexc::experimental::impl {

// Deterministic tagged chains. Each variable-length loop must have a
// disjoint exit. Tags are written directly at the transition boundary.
struct Tagged {
  Kernel k;
  unsigned char tables[4096]{};
  size_t tags[66]{};

  bool build(const Program& p) {
    Sequence plan(p);
    if (!plan.valid || plan.end_run.length || p.sets.size() > 16) return false;
    for (size_t t = 0; t < p.sets.size(); ++t)
      for (int b = 0; b < 256; ++b) tables[256 * t + b] = p.sets[t].has(b);
    std::vector<size_t> failures;
    k.begin();
    k.save(0);
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::save) {
        k.save(n.a);
        continue;
      }
      bool loop = n.op == Op::alt;
      if (loop) {
        n = p.code[n.a];
        if (n.b != pc) return false;
      }
      if (n.op != Op::byte) return false;
      Interval set(p.sets[n.a]);
      auto empty = k.end_check();
      auto top = k.code.size();
      auto mismatch = k.branch(k.predicate(n.a, set.lo == set.hi ? set.lo : -1));
      k.increment();
      if (loop) {
        auto end = k.end_check();
        auto jump = k.branch(Kernel::different);
        k.patch(jump, top);
        for (auto i : {empty, end, mismatch}) k.patch(i, k.code.size());
      } else {
        failures.push_back(empty);
        failures.push_back(mismatch);
      }
    }
    auto complete = k.end_check();
    for (auto offset : failures) k.patch(offset, k.code.size());
    k.finish(0);
    k.patch(complete, k.code.size());
    k.save(1);
    k.finish(1);
    return k.publish();
  }

  bool match(View s) { return k(s, tables, tags); }
};

}  // namespace rexc::experimental::impl

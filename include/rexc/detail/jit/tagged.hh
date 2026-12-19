#pragma once
#include "../engine/sequence.hh"
#include "jit_kernel.hh"

namespace rexc::detail {

// Deterministic tagged chains. Each variable-length loop must have a
// disjoint exit. Tags are written directly at the transition boundary.
struct Tagged {
  Kernel k;

  // Every referenced table is filled before its code is published.
  // Leave unused slots untouched even under make_unique value initialization.
  Tagged() {}

  unsigned char tables[4096];
  size_t tags[2 * Names::compact]{};

  // Validate the chain before allocating the native code and class tables.
  static std::unique_ptr<Tagged> anchored(const Program& p, bool allow_prefix) {
    if (p.code.empty() || p.code.size() > limit ||
        p.names.size() > Names::compact)
      return {};
    bool lazy = false;
    // Every tag must be on the main chain. Branch bodies can only
    // consume one byte and cannot bypass a tag. Prefix mode permits
    // a terminal greedy loop, since it needs no lookahead to exit.
    if (p.code[p.entry].op != Op::begin || p.code[p.entry].a) return {};
    bool saved[2 * Names::compact]{};
    int pc = p.code[p.entry].b;
    while (pc && p.code[pc].op != Op::end) {
      auto n = p.code[pc];
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size())) return {};
        saved[n.a] = true;
      } else if (n.op == Op::alt || n.op == Op::lazy) {
        if (n.op == Op::lazy) lazy = true;
        auto child = p.code[n.a];
        if (child.op != Op::byte || (child.b != pc && child.b != n.b)) return {};
        int tail = n.b;
        while (p.code[tail].op == Op::save) tail = p.code[tail].b;
        auto next = p.code[tail];
        if (tail && next.op != Op::end &&
            (next.op != Op::byte ||
             !Candidate::disjoint(p.sets[child.a], p.sets[next.a])))
          return {};
      } else if (n.op != Op::byte)
        return {};
      pc = n.b;
    }
    bool prefix = !pc;
    if (prefix) {
      if (!allow_prefix || lazy) return {};
    } else if (p.code[pc].b || p.code[pc].a)
      return {};
    for (size_t i = 2; i < 2 * p.names.size(); ++i)
      if (!saved[i]) return {};
    auto kernel = std::make_unique<Tagged>();
    if (!kernel->emit(p, prefix, true)) return {};
    return kernel;
  }

  bool build(const Program& p, bool prefix = false) {
    if (!k.code.empty() || p.names.size() == 0 ||
        p.names.size() > std::size(tags) / 2 || p.code.empty() ||
        p.code.size() > limit)
      return false;
    Sequence plan(p);
    return plan.valid && !plan.end_run.length && emit(p, prefix, false);
  }

  bool match(View s) { return k(s, tables, tags); }

 private:
  bool emit(const Program& p, bool prefix, bool anchored) {
    // Literal and negated-literal predicates use immediate operands.
    // Only more complex classes consume a table slot.
    int sets[16];
    int used = 0;
    // At most one input guard and one mismatch branch per byte.
    // Every patch offset is bounded by KernelCode::max_bytes.
    static_assert(KernelCode::max_bytes < UINT16_MAX);
    std::uint16_t failures[2 * limit];
    size_t count = 0;
    k.code.reserve(32 * (p.code.size() + 1));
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
          failures[count++] = static_cast<std::uint16_t>(
              checked == 1 ? k.end_check() : k.need(checked));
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
          p.sets[n.a].expand(tables + 256 * table);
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
        failures[count++] = static_cast<std::uint16_t>(mismatch);
      }
    }
    if (prefix) {
      k.save(1);
      k.finish(1);
    }
    auto complete = prefix ? 0 : k.end_check();
    for (size_t i = 0; i < count; ++i) k.patch(failures[i], k.code.size());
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
};

}  // namespace rexc::detail

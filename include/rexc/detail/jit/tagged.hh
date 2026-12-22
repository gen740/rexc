#pragma once
#include <utility>

#include "../engine/sequence.hh"
#include "jit_kernel.hh"

namespace rexc::detail {

// Deterministic tagged chains. Each variable-length loop must have a
// disjoint exit. Tags are written directly at the transition boundary.
struct Tagged {
  Kernel k;
  std::unique_ptr<unsigned char[]> storage;
  const unsigned char* tables = nullptr;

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
    if (k.image || p.names.size() == 0 || p.names.size() > inline_slots ||
        p.code.empty() || p.code.size() > limit)
      return false;
    Sequence plan(p);
    return plan.valid && !plan.end_run.length && emit(p, prefix, false);
  }

  bool match(View s, size_t* tags) const { return k(s, tables, tags); }

 private:
  // The scalar guard and the vector loop must recognize the same set.
  // Only non-contiguous sets with multiple exclusions need a table.
  struct Predicate {
    Interval range;
    int excluded = -1;
    int table = 0;

    explicit Predicate(Bits bytes) : range(bytes) {
      if (range.hi >= 0) return;
      bytes.invert();
      Interval inverse(bytes);
      if (inverse.lo == inverse.hi) excluded = inverse.lo;
    }

    bool indirect() const { return range.hi < 0 && excluded < 0; }

    size_t mismatch(TargetCode& out) const {
      if (range.lo == range.hi) return out.branch(out.predicate(0, range.lo));
      if (range.hi > range.lo) return out.range_mismatch(range.lo, range.hi);
      if (excluded < 0) return out.branch(out.predicate(table));
      out.predicate(0, excluded);
      return out.branch(TargetCode::equal);
    }

    void repeat(TargetCode& out, [[maybe_unused]] int& packed) const {
      if (range.lo == range.hi) {
        out.repeat_byte(static_cast<unsigned char>(range.lo), false);
      } else if (range.hi > range.lo) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSE2)
        out.skip_range(range.lo, range.hi);
#endif
        out.repeat_range(range.lo, range.hi);
      } else if (excluded >= 0) {
        auto byte = static_cast<unsigned char>(excluded);
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
        out.skip_except(byte);
#endif
        out.repeat_byte(byte, true);
      } else {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
        packed = std::max(packed, table + 1);
        out.skip_set(table);
#endif
        out.repeat_set(table);
      }
    }
  };

  bool emit(const Program& p, bool prefix, bool anchored) {
    // Literals, negated literals and intervals use immediate operands.
    // Only more complex classes consume a table slot.
    int sets[16];
    int used = 0;
    int packed = 0;
    // At most one input guard and one mismatch branch per byte.
    // Every patch offset is bounded by KernelCode::max_bytes.
    static_assert(KernelCode::max_bytes < UINT16_MAX);
    std::uint16_t failures[2 * limit];
    size_t count = 0;
    TargetCode out;
    out.begin();
    out.save(0);
    unsigned checked = 0;
    int stop_byte = -1, previous = -1;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (anchored && (n.op == Op::begin || n.op == Op::end)) continue;
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size())) return false;
        out.save(n.a, anchored ? 2 * Names::compact : inline_tags);
        continue;
      }
      const bool branch = n.op == Op::alt || n.op == Op::lazy;
      if (branch) n = p.code[n.a];
      if (n.op != Op::byte) return false;
      const bool run = branch && n.b == pc;
      [[maybe_unused]] const bool continued = previous == n.a;
      previous = branch ? -1 : n.a;
      // A negated singleton run stops at its delimiter or EOF. Saves
      // preserve this fact. The bounds check is still required.
      int delimiter = std::exchange(stop_byte, -1);
      if (!branch) {
        // Hoist the length check over consecutive mandatory bytes.
        if (!checked) {
          for (int i = pc; p.code[i].op == Op::byte; i = p.code[i].b) ++checked;
          failures[count++] = static_cast<std::uint16_t>(
              checked == 1 ? out.end_check() : out.need(checked));
        }
        --checked;
        if (delimiter >= 0 && p.sets[n.a].has(delimiter)) {
          out.increment();
          continue;
        }
      }
      Predicate test(p.sets[n.a]);
      if (test.indirect()) {
        while (test.table < used && sets[test.table] != n.a) ++test.table;
        if (test.table == used) {
          if (size_t(used) >= std::size(sets)) return false;
          sets[used++] = n.a;
        }
      }
      // A zero-minimum run can be empty. Reuse the optional-byte
      // guard to avoid vector setup in that case. A preceding mandatory
      // byte of the same class already covers the first iteration of +.
      bool probe = !run;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
      probe |= !continued && test.range.lo != test.range.hi;
#endif
      size_t empty = 0, mismatch = 0;
      if (probe) {
        if (branch) empty = out.end_check();
        mismatch = test.mismatch(out);
        out.increment();
        if (!branch) {
          failures[count++] = static_cast<std::uint16_t>(mismatch);
          continue;
        }
      }
      if (run) {
        test.repeat(out, packed);
        stop_byte = test.excluded;
      }
      if (probe) {
        out.patch(empty, out.size());
        out.patch(mismatch, out.size());
      }
    }
    if (prefix) {
      out.save(1);
      out.finish(1);
    }
    auto complete = prefix ? 0 : out.end_check();
    for (size_t i = 0; i < count; ++i) out.patch(failures[i], out.size());
    // A failed search attempt reports how many bytes it consumed so the
    // caller can bound work across overlapping candidates.
    if (prefix) out.save(1);
    out.finish(0);
    if (!prefix) {
      out.patch(complete, out.size());
      out.save(1);
      out.finish(1);
    }
    // Only materialize the classes referenced by table loads. Kernels
    // using immediate comparisons never dereference the table argument.
    if (out.failed) return false;
    if (used) {
      // The table register points at scalar row zero. Vector lookups use
      // negative offsets into the adjacent packed class bitsets.
      static_assert(sizeof(Bits) == 32);
      storage = std::make_unique_for_overwrite<unsigned char[]>(32 * packed +
                                                                256 * used);
      auto base = storage.get() + 32 * packed;
      for (int i = 0; i < packed; ++i)
        std::memcpy(base - 32 * (i + 1), p.sets[sets[i]].words, 32);
      for (int i = 0; i < used; ++i) p.sets[sets[i]].expand(base + 256 * i);
      tables = base;
    }
    return k.publish(out);
  }
};

}  // namespace rexc::detail

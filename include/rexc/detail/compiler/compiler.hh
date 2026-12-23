#pragma once
#include "../base/storage.hh"
#include "../core/parser.hh"
#include "../engine/history.hh"
#include "program.hh"

namespace rexc::detail {

struct Compiler : Parser {
  constexpr explicit Compiler(View pattern = {}, bool dynamic = false,
                              Error* report = nullptr)
      : Parser{pattern, dynamic, report} {}

  static constexpr size_t state_limit = 512;
  static constexpr size_t dynamic_states = 2048;

  struct CountedRepeat {
    int set;
    size_t minimum, maximum;
    bool whole;
  };

  constexpr base::Option<CountedRepeat> lower_counted(int threshold) {
    auto n = tree[root];
    // Absolute anchors reduce every operation to one full-width check.
    // Keep captures and line anchors on the normal lowering path.
    bool whole = false;
    if (n.op == Op::seq && !line_anchors && tree[n.b].op == Op::end) {
      auto prefix = tree[n.a];
      if (prefix.op != Op::seq || tree[prefix.a].op != Op::begin) return {};
      n = tree[prefix.b];
      whole = true;
    }
    if (n.op != Op::repeat || n.b <= 0 || n.c < (whole ? 1 : threshold) ||
        tree[n.a].op != Op::byte)
      return {};
    if (!check(repeat_cost(n) + (whole ? 2 : 0) < instruction_limit(),
               "expanded program too large"))
      return {};
    p.code.push_back({Op::accept});
    p.min_bytes = n.b;
    return CountedRepeat{tree[n.a].a, size_t(n.b), size_t(n.c), whole};
  }

  // Epsilon closure. End assertions are traversed only to decide acceptance.
  constexpr void close(Bits& seen, int pc, bool start, bool end,
                       bool boundary) const {
    if (seen.has(pc)) return;
    seen.set(pc);
    auto n = p.code[pc];
    if (n.op == Op::alt || n.op == Op::lazy)
      close(seen, n.a, start, end, boundary);
    if (n.op == Op::alt || n.op == Op::lazy || n.op == Op::save ||
        (n.op == Op::boundary && boundary) || (n.op == Op::begin && start) ||
        (n.op == Op::end && end))
      close(seen, n.b, start, end, boundary);
  }

  // State zero carries begin-of-input context. Never intern it as an
  // ordinary destination, even if its raw PCs and left context recur.
  static constexpr size_t state_hash(const Bits& raw, bool left) {
    auto x = raw.words[0] ^ base::rotl(raw.words[1], 13) ^
             base::rotl(raw.words[2], 31) ^ base::rotl(raw.words[3], 47);
    x ^= left ? 0x9e3779b97f4a7c15ULL : 0;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return size_t(x ^ (x >> 31));
  }

  constexpr Bits classify(int (&reps)[256]) {
    check(!p.code.empty() && p.code.size() <= limit && p.width == 0 &&
              size_t(p.entry) < p.code.size(),
          "invalid DFA input");
    auto boundaries = byte_cuts(p.sets, has_boundary);
    boundaries.for_each([&](int c) {
      check(size_t(p.width) < base::size(reps), "DFA class limit exceeded");
      reps[p.width++] = c;
    });
    auto& classes = p.classes.write();
    for (int i = 0; i < p.width; ++i) {
      int end = i + 1 == p.width ? 256 : reps[i + 1];
      base::fill(classes.begin() + reps[i], classes.begin() + end,
                 static_cast<unsigned char>(i));
    }
    return boundaries;
  }

  constexpr void determinize(auto emit_edge) {
    int reps[256];
    auto boundaries = classify(reps);
    const auto& classes = p.classes;
    auto estimate = p.length + 2;
    p.rows.reserve(estimate);
    if (!__builtin_is_constant_evaluated()) p.edges.reserve(estimate * p.width);
    // A straight program has one possible successor per consuming
    // instruction. Saves do not affect acceptance. Number rows by byte
    // position and send every failed predicate to one shared sink.
    if (dynamic && p.straight) {
      const int sink = int(p.length) + 1;
      int row = 0;
      bool accepts = true;
      for (int pc = p.entry; pc; pc = p.code[pc].b) {
        auto n = p.code[pc];
        if (n.op != Op::byte) {
          // Interior anchors cannot succeed on this unique path.
          if (n.op == Op::begin && row != 0) accepts = false;
          if (n.op == Op::end && row != sink - 1) accepts = false;
          continue;
        }
        ++row;
        p.rows.push_back({false});
        const auto& set = p.sets[n.a];
        for (int k = 0; k < p.width; ++k)
          emit_edge(set.has(reps[k]) ? row : sink);
      }
      p.rows.push_back({accepts});
      p.rows.push_back({false});
      for (int k = 0; k < 2 * p.width; ++k) emit_edge(sink);
      return;
    }
    // Intern the destinations before epsilon expansion. Many byte classes
    // share a destination, especially the rejecting state.
    base::Vec<Bits> states;
    states.reserve(estimate);
    // intern() writes the context before a new state can be read.
    base::Array<bool, dynamic_states> previous;
    previous[0] = false;
    Bits first;
    first.set(p.entry);
    states.push_back(first);
    static_assert(dynamic_states <= UINT16_MAX && state_limit <= dynamic_states);
    // Keep small patterns allocation-free here. Double at half capacity.
    // Compare the full key on collisions and bound hostile probe chains.
    uint16_t small[256]{};
    base::Vec<uint16_t> table;
    auto index = small;
    size_t capacity = base::size(small);
    bool overflow = false;
    auto find = [&](const Bits& raw, bool left) {
      auto slot = state_hash(raw, left) & (capacity - 1);
      for (size_t probes = 0;; ++probes) {
        auto id = index[slot];
        if (!id || (states[id] == raw && previous[id] == left)) return slot;
        if (dynamic && probes >= 63) {
          overflow = true;
          return size_t(0);
        }
        slot = (slot + 1) & (capacity - 1);
      }
    };
    auto intern = [&](const Bits& raw, bool left) {
      if (overflow) return 0;
      auto slot = find(raw, left);
      if (overflow) return 0;
      if (index[slot]) return int(index[slot]);
      auto id = states.size();
      if (dynamic ? id >= dynamic_states : wide_static && id >= state_limit) {
        overflow = true;
        return 0;
      }
      check(dynamic || id < state_limit, "DFA state limit exceeded");
      if (id > capacity / 2) {
        capacity *= 2;
        table.assign(capacity, 0);
        index = table.data();
        for (size_t j = 1; j < id; ++j)
          index[find(states[j], previous[j])] = static_cast<uint16_t>(j);
        slot = find(raw, left);
        if (overflow) return 0;
      }
      previous[id] = left;
      states.push_back(raw);
      index[slot] = static_cast<uint16_t>(id);
      return int(id);
    };
    // Lowering emits most consuming instructions immediately after their
    // successor. Intersect a row with each column and shift all such PCs
    // together. Only jumps to non-adjacent successors need a scatter.
    uint64_t columns[256];
    uint64_t jumps = 0;
    bool words[256];
    const bool packed = dynamic && p.code.size() <= 64;
    if (packed) {
      base::fill_n(columns, p.width, 0);
      if (has_boundary)
        for (int k = 0; k < p.width; ++k) words[k] = word(reps[k]);
      for (size_t j = 1; j < p.code.size(); ++j) {
        auto n = p.code[j];
        if (n.op != Op::byte) continue;
        auto bit = uint64_t{1} << j;
        if (n.b != int(j) - 1) jumps |= bit;
        auto mask = p.sets[n.a];
        for (int w = 0; w < 4; ++w) mask.words[w] &= boundaries.words[w];
        mask.for_each([&](int c) { columns[classes[c]] |= bit; });
      }
    }
    base::Vec<Bits> targets;
    if (!has_boundary &&
        (__builtin_is_constant_evaluated() || (dynamic && !packed)))
      targets.resize(p.width);
    int dead[2]{};
    size_t work = 0;
    for (size_t i = 0; !overflow && i < states.size(); ++i) {
      // Leave constexpr budget for freezing and matching. Branch-heavy
      // graphs can exhaust it well before reaching the DFA row limit.
      if (wide_static) {
        work += p.width;
        for (auto w : states[i].words) work += 4 * base::popcount(w);
        if (work > 4800) {
          overflow = true;
          break;
        }
      }
      Bits active, crossing, final;
      states[i].for_each([&](int j) {
        close(active, j, i == 0, false, false);
        if (has_boundary) close(crossing, j, i == 0, false, true);
        if (has_anchor || has_boundary)
          close(final, j, i == 0, true, previous[i]);
      });
      p.rows.push_back({(has_anchor || has_boundary ? final : active).has(0)});
      if (packed) {
        auto offset = p.edges.size();
        p.edges.resize(offset + p.width);
        auto* out = p.edges.data() + offset;
        // Word transitions need independent targets for each left
        // context, including the empty subset. Only consuming PCs matter.
        auto row = [&]<bool Boundary>() {
          uint64_t last[2]{};
          int dest[2]{};
          for (int k = 0; k < p.width; ++k) {
            bool right = Boundary && words[k];
            auto mask = Boundary && previous[i] != right ? crossing.words[0]
                                                         : active.words[0];
            auto hits = mask & columns[k];
            if (!hits) {
              if (!dead[right]) dead[right] = intern(Bits{}, right);
              out[k] = dead[right];
              continue;
            }
            if (hits != last[right]) {
              Bits raw;
              raw.words[0] = (hits & ~jumps) >> 1;
              for (auto w = hits & jumps; w; w &= w - 1)
                raw.set(p.code[base::countr_zero(w)].b);
              dest[right] = intern(raw, right);
              last[right] = hits;
            }
            out[k] = dest[right];
          }
        };
        if (has_boundary)
          row.template operator()<true>();
        else
          row.template operator()<false>();
        continue;
      }
      // Transpose wider rows once, visiting only the classes accepted
      // by each active instruction. Preserve class order for state IDs.
      if (!targets.empty()) {
        if (i) base::fill(targets.begin(), targets.end(), Bits{});
        active.for_each([&](int j) {
          auto n = p.code[j];
          if (n.op != Op::byte) return;
          auto mask = p.sets[n.a];
          for (int w = 0; w < 4; ++w) mask.words[w] &= boundaries.words[w];
          mask.for_each([&](int c) { targets[classes[c]].set(n.b); });
        });
        int dest = 0;
        for (int k = 0; k < p.width; ++k) {
          if (!k || targets[k] != targets[k - 1])
            dest = intern(targets[k], false);
          emit_edge(dest);
        }
        continue;
      }
      for (int k = 0; k < p.width; ++k) {
        int c = reps[k];
        Bits raw;
        bool right = has_boundary && word(c);
        (previous[i] != right ? crossing : active).for_each([&](int j) {
          auto n = p.code[j];
          if (n.op == Op::byte && p.sets[n.a].has(c)) raw.set(n.b);
        });
        emit_edge(intern(raw, right));
      }
    }
    if (overflow) p.rows.clear();
  }

  template <class Alphabet = decltype(nullptr)>
  [[gnu::always_inline]] constexpr void parse_tree(Alphabet alphabet = nullptr) {
    auto bound = base::min<size_t>(limit, pattern.size());
    // Size both dynamic buffers from the input as well as the inline
    // DFA budget. A long class or a large repeat can still skew either
    // estimate, so keep the initial reservation bounded.
    auto initial = dynamic ? base::min(pattern.size(), dynamic_limit) : bound;
    tree.reserve(base::max(initial, base::min<size_t>(limit, 2 * bound + 1)));
    if constexpr (requires { alphabet->sets.reserve(bound); })
      alphabet->sets.reserve(base::min<size_t>(bound, 8));
    else
      p.sets.reserve(base::min<size_t>(bound, 32));
    read_tree(alphabet);
  }

  template <class Alphabet = decltype(nullptr)>
  [[gnu::always_inline]] constexpr void parse(Alphabet alphabet = nullptr) {
    parse_tree(alphabet);
    lower_tree();
  }

  constexpr void lower_tree() {
    if (failed()) return;
    // The source already contains the repeated predicates. When the copies
    // alone exceed the estimate, reserve the next growth step or enough
    // for the copies and the remaining syntax tree, whichever is larger.
    auto bound = base::min<size_t>(limit, pattern.size() + 2);
    if (dynamic) {
      bound = base::max(bound, base::min(pattern.size(), dynamic_limit));
      if (repeated_bytes > bound)
        bound = base::min(dynamic_limit,
                          base::max(2 * bound, repeated_bytes + tree.size()));
    }
    p.code.reserve(bound);
    p.code.push_back({Op::accept});
    auto n = tree[root];
    if (n.op == Op::repeat && n.c < 0 && tree[n.a].op == Op::byte) {
      p.run_set = tree[n.a].a;
      p.minimum = n.b;
    } else if (n.op == Op::repeat && n.b > 0) {
      // At least one greedy, unbounded repetition of a single predicate
      // absorbs any extra bytes. Preserve the graph for limits and oracles.
      auto inner = tree[n.a];
      if (inner.op == Op::repeat && inner.b > 0 && inner.c < 0 &&
          tree[inner.a].op == Op::byte) {
        p.run_set = tree[inner.a].a;
        p.minimum = size_t(inner.b) * n.b;
      }
    }
    p.entry = lower(root, 0);
    if (failed()) return;
    if (p.code.size() > 1) {
      // A wide counted repeat may expand a tiny tree into thousands of
      // instructions. Compute its lower bound on the original tree instead.
      auto entry = p.code[p.entry];
      bool empty_exit = entry.op == Op::alt && !entry.b && entry.a < p.entry;
      if (p.code.size() > limit && tree.size() <= limit &&
          (!empty_exit || n.op == Op::alt)) {
        uint16_t widths[limit];
        for (size_t i = 0; i < tree.size(); ++i) {
          auto t = tree[i];
          unsigned width = 0;
          switch (t.op) {
            case Op::seq:
              width = widths[t.a] + widths[t.b];
              break;
            case Op::alt:
              width = base::min(widths[t.a], widths[t.b]);
              break;
            case Op::group:
              width = widths[t.a];
              break;
            case Op::repeat:
            case Op::lazy_repeat:
              width = unsigned(t.b) * widths[t.a];
              break;
            case Op::byte:
              width = 1;
              break;
            case Op::literal:
              width = t.b - t.a;
              break;
            default:
              break;
          }
          widths[i] = uint16_t(base::min(width, 65535u));
        }
        p.min_bytes = widths[root];
        if (empty_exit) empty_after = widths[n.a];
        return;
      }
      // Instructions are emitted backwards. The only forward edges are
      // loop bodies, which are optional at the split. A scalar consumes
      // at least one byte, so this lower bound also holds for UTF-8.
      uint16_t local[limit];
      base::Vec<uint16_t> big;
      if (p.code.size() > limit) big.resize(p.code.size());
      auto widths = big.empty() ? local : big.data();
      widths[0] = 0;
      for (int i = 1; i < int(p.code.size()); ++i) {
        auto ins = p.code[i];
        auto width = widths[ins.b];
        if ((ins.op == Op::lazy || ins.op == Op::alt) && ins.a < i)
          width = base::min(width, widths[ins.a]);
        widths[i] = width + (ins.op == Op::byte);
      }
      p.min_bytes = widths[p.entry];
      // An unconditional empty second branch wins at every position
      // once the preferred branch cannot consume its minimum width.
      if (empty_exit) empty_after = widths[entry.a];
    }
  }

  constexpr Program build() {
    parse();
    return finish();
  }

  constexpr Program finish() {
    if (!line_anchors && p.names.size() <= Names::compact &&
        p.code.size() <= limit && !(dynamic && History::supports(p))) {
      determinize([&](int state) { p.edges.push_back(state); });
      if (dynamic && p.rows.empty()) {
        p.rows.clear();
        p.edges.clear();
        // No native full-match table survives overflow. Unordered,
        // disjoint ranges may now share a lazy search column.
        if (!__builtin_is_constant_evaluated() && p.width > 8 &&
            p.names.size() == 1)
          p.width =
              partition_bytes(p.classes.write(), p.sets, 256, has_boundary, 256);
      }
    }
    return base::move(p);
  }
};

}  // namespace rexc::detail

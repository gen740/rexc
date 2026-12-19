#pragma once
#include <algorithm>
#include <cassert>
#include <memory>
#include <mutex>
#include <variant>

#include "../engine/bidirectional.hh"
#include "../engine/token_dfa.hh"
#include "../scan/branch_filter.hh"
#include "../scan/choice_window.hh"
#include "../scan/delimited.hh"
#include "../scan/fixed_mask.hh"
#include "../scan/key_choices.hh"
#include "../scan/keywords.hh"
#include "../scan/ordered_scan.hh"
#include "../scan/required.hh"

namespace rexc::detail {

// A prefix can advance the start. An interior witness can only reject.
// Both are independent of how a surviving candidate is executed.
struct Prefilter {
  std::unique_ptr<SharedPrefix> prefix;
  Required required;
  int first = -1, second = -1;

  void build(const Program& p) {
    auto op = p.code[p.entry].op;
    if (p.code.size() <= limit && (op == Op::alt || op == Op::byte)) {
      SharedPrefix plan;
      if (plan.collect(p, p.entry)) {
        for (size_t i = 0; i < plan.length; ++i)
          plan.filter.add(static_cast<unsigned char>(plan.text[i]), i);
        prefix = std::make_unique<SharedPrefix>(plan);
        return;
      }
    }
    witness(
        p, [&](int id) { return Interval(p.sets[id]); },
        [&](int id) { return p.sets[id]; });
  }

  void witness(const Program& p, auto interval, auto ascii) {
    required.build(p, interval, ascii);
  }

  size_t next_candidate(View s, size_t start) const {
    if (start > s.size()) return View::npos;
    if (prefix) return prefix->next(s, start);
    return required.possible(s, start) ? start : View::npos;
  }

  bool possible_suffix(View s, size_t start, int byte) const {
    if (byte >= 0 && s.find(char(byte), start) == View::npos) return false;
    return first < 0 || (s.size() >= 2 && start <= s.size() - 2 &&
                         scan_pair<false>(s, start, s.size() - 2, first, second,
                                          1) != View::npos);
  }
};

// A whole-line repetition can only match one complete LF-delimited
// slice. Keep decoding and character membership specific to the alphabet.
struct LineRun {
  int set = -1;
  size_t minimum = 0;

  static LineRun detect(const Program& p, auto accepts_lf) {
    auto head = p.code[p.entry];
    if (head.op != Op::begin || !head.a || p.names.size() != 1) return {};
    int pc = head.b;
    size_t count = 0;
    while (p.code[pc].op == Op::byte) {
      ++count;
      pc = p.code[pc].b;
    }
    int id = Delimited::star(p, pc);
    if (id < 0 || accepts_lf(id)) return {};
    auto end = p.code[p.code[pc].b];
    if (end.op != Op::end || !end.a || end.b) return {};
    for (int i = head.b; i != pc; i = p.code[i].b)
      if (p.code[i].a != id) return {};
    return {id, count};
  }

  template <class Accept, class Emit>
  void each(View s, size_t start, Accept accept, Emit emit) const {
    if (start && s[start - 1] != '\n') {
      start = s.find('\n', start);
      if (start == View::npos) return;
      ++start;
    }
    for (;;) {
      auto stop = s.find('\n', start);
      auto line = s.substr(start, stop - start);
      if (line.size() >= minimum && accept(line) && emit(line)) return;
      if (stop == View::npos) return;
      start = stop + 1;
    }
  }

  Capture search(View s, size_t start, auto accept) const {
    Capture hit;
    each(s, start, accept, [&](View line) {
      hit = line;
      return true;
    });
    return hit;
  }

  size_t count(View s, auto accept) const {
    size_t hits = 0;
    each(s, 0, accept, [&](View) {
      ++hits;
      return false;
    });
    return hits;
  }
};

struct Bounds {
  size_t maximum_width = View::npos;
  bool whole_search = false, any_line_byte = false;
  LineRun lines;

  bool accepts_line(const Program& p, View line) const {
    if (any_line_byte) return true;
    const auto& set = p.sets[lines.set];
    for (unsigned char c : line)
      if (!set.has(c)) return false;
    return true;
  }

  Interval final_range{Bits{}};
};

// Facts are computed before determinization. No references survive the
// move of the lowered program into its final storage.
struct Analysis {
  Node head;
  bool compact, captured, anchored, lazy = false, cyclic = false;
  size_t splits = 0;
  size_t columns;
  Bounds bounds;
  int first = -1, second = -1;
  int entry;

  bool alternatives() const { return !captured && head.op == Op::alt; }

  // The lowered graph has the same shape in both alphabets. Width and
  // byte-pair proofs below require byte predicates, never scalar set IDs.
  Analysis(const Program& p, size_t predicates)
      : head(p.code[p.entry]),
        compact(p.code.size() <= limit),
        captured(p.names.size() > 1),
        anchored(head.op == Op::begin && !head.a),
        columns(predicates),
        entry(p.entry) {
    while (p.code[entry].op == Op::save && !(p.code[entry].a & 1))
      entry = p.code[entry].b;
  }

  explicit Analysis(const Program& p) : Analysis(p, p.sets.size()) {
    if (p.straight && !anchored) return;
    bool final_anchor = anchored, mandatory_last = true;
    int prev[limit];
    const bool track = compact && captured && !p.straight;
    if (track) std::fill_n(prev, p.code.size(), 0);
    for (int pc = 1; pc < int(p.code.size()); ++pc) {
      auto n = p.code[pc];
      auto edge = [&](int dst) {
        if (track) prev[dst] = prev[dst] ? -1 : pc;
        cyclic |= dst >= pc;
        if (!dst) {
          mandatory_last &= pc == 1;
          final_anchor &= n.op == Op::end && !n.a;
        }
      };
      edge(n.b);
      if (n.op == Op::alt || n.op == Op::lazy) {
        ++splits;
        lazy |= n.op == Op::lazy;
        edge(n.a);
      }
    }
    if (final_anchor && !cyclic) bounds.maximum_width = p.length;
    bounds.whole_search = final_anchor && !captured && !p.straight;
    if (head.op == Op::begin && head.a && !captured) {
      bounds.lines =
          LineRun::detect(p, [&](int id) { return p.sets[id].has(10); });
      if (bounds.lines.set >= 0) {
        Bits dot;
        dot.set(10);
        dot.invert();
        bounds.any_line_byte = p.sets[bounds.lines.set] == dot;
      }
    }
    if (compact && mandatory_last && p.min_bytes && p.code[1].op == Op::byte) {
      Interval r(p.sets[p.code[1].a]);
      if (r.hi > r.lo && r.hi - r.lo < 32) bounds.final_range = r;
    }
    if (!track) return;
    auto incoming = [&](int pc) {
      while (pc != p.entry && prev[pc] > 0) {
        pc = prev[pc];
        auto n = p.code[pc];
        if (n.op != Op::save) return n.op == Op::byte ? pc : -1;
      }
      return -1;
    };
    int b = incoming(0);
    if (b <= 0) return;
    int a = incoming(b);
    if (a <= 0) return;
    Interval x(p.sets[p.code[a].a]), y(p.sets[p.code[b].a]);
    if (x.lo >= 0 && x.lo == x.hi && y.lo >= 0 && y.lo == y.hi) {
      first = x.lo;
      second = y.lo;
    }
  }
};

// The search engine is exclusive. Full-match tables, tag extraction and
// the fallback program may still be needed by other operations.
class SearchEngine {
  struct Deferred {
    std::once_flag ready;
    std::unique_ptr<Bidirectional> plan;
    bool needs_full = false;
    std::once_flag full_ready;
    std::unique_ptr<Program> full;
  };

  std::variant<std::monostate, std::unique_ptr<FixedMask>,
               std::unique_ptr<KeyChoices>, std::unique_ptr<ChoiceWindow>,
               std::unique_ptr<BranchFilter>, std::unique_ptr<TokenDfa>,
               std::unique_ptr<Keywords>, std::unique_ptr<OrderedScan>,
               std::unique_ptr<Bidirectional>, std::unique_ptr<Deferred>>
      value;

 public:
  template <class T>
  T* get() const {
    auto slot = std::get_if<std::unique_ptr<T>>(&value);
    return slot ? slot->get() : nullptr;
  }

  template <class T>
  void set(std::unique_ptr<T> plan) {
    assert(empty());
    if (plan) value = std::move(plan);
  }

  bool empty() const { return value.index() == 0; }

  void defer(bool full = false) {
    auto plan = std::make_unique<Deferred>();
    plan->needs_full = full;
    set(std::move(plan));
  }

  // A search never reads the full-match table. Build it on a private
  // graph so simultaneous searches can keep using the original program.
  const Program& full_program(const Program& p) const {
    auto d = get<Deferred>();
    if (!d || !d->needs_full) return p;
    std::call_once(d->full_ready, [&] {
      Compiler compiler{View{}, true};
      compiler.p = p;
      d->full = std::make_unique<Program>(compiler.finish());
    });
    return *d->full;
  }

  bool needs_entry() const {
    return !get<TokenDfa>() && !get<Bidirectional>() && !get<Deferred>();
  }

  Bidirectional* scanner(const Program& p) const {
    auto deferred = get<Deferred>();
    if (!deferred) return get<Bidirectional>();
    std::call_once(deferred->ready, [&] {
      auto plan = std::make_unique<Bidirectional>();
      if (plan->build(p)) deferred->plan = std::move(plan);
    });
    return deferred->plan.get();
  }
};

// Policy only. A split followed by a long suffix can exhaust the subset
// cache even with two predicates. Include the observed result of finish()
// when selecting a searcher. Keep small loops eligible for tagged JIT.
struct Planner {
  const Analysis& facts;

  // Keyword and token engines are exclusive. A scalar projection may
  // reject non-ASCII input and defer it to the original scalar graph.
  void select(SearchEngine& engine, const Program& p, bool boundary,
              auto keyword_set, auto&& predicates, bool scalar) const {
    if (!engine.empty()) return;
    if (boundary) engine.set(Keywords::build(p, keyword_set));
    if (!engine.empty() || !facts.captured || p.names.size() <= inline_slots ||
        (scalar && p.code.size() > 4096))
      return;
    TokenDfa plan;
    if (plan.build(p, predicates(), scalar))
      engine.set(std::make_unique<TokenDfa>(std::move(plan)));
  }

  void ordered(SearchEngine& engine, const Program& p, auto ascii) const {
    OrderedScan plan;
    if (plan.build(p, ascii))
      engine.set(std::make_unique<OrderedScan>(std::move(plan)));
  }

  // Two selective heads already provide the lazy scanner's entry
  // filter. Avoid eager subset expansion for branching, cyclic tails.
  bool prefer_lazy_pair(const Program& p) const {
    if (!facts.alternatives() || !facts.compact || !facts.cyclic ||
        facts.splits * facts.columns < 64 || !p.min_bytes)
      return false;
    TripleKeys pair;
    return pair.add(p, facts.head.a, 0) && pair.add(p, facts.head.b, 1);
  }

  bool prefer_ordered(bool boundary) const {
    return facts.alternatives() && facts.compact && facts.lazy &&
           facts.columns >= 20 && !boundary;
  }

  // Wide cyclic graphs already need a span finder. Reuse it for
  // a single capture instead of also determinizing the entire graph.
  bool prefer_span(const Program& p) const {
    return p.names.size() == 2 && facts.cyclic && !facts.lazy &&
           facts.head.op != Op::begin && facts.columns >= 5 &&
           facts.splits * facts.columns >= 64 && p.min_bytes;
  }

  bool prefer_tagged(const Program& p) const {
    if (!facts.captured || !facts.compact || p.straight) return false;
    bool branching = facts.splits * (facts.columns + p.names.size()) >= 64;
    if (facts.head.op == Op::begin) return branching;
    if (prefer_span(p)) return true;
    return (branching || (!facts.cyclic && facts.splits > 1)) &&
           facts.columns >= 5 && p.names.size() > 2 &&
           p.names.size() <= inline_slots && p.min_bytes;
  }

  enum class Ordered { skip, first, fallback };

  Ordered extraction(const Program& p, const Prefilter& filter) const {
    if (p.straight || !facts.captured || p.names.size() > inline_slots ||
        !facts.compact)
      return Ordered::skip;
    // A mandatory byte and a deterministic tagged scan can handle
    // rejection and extraction without a second automaton.
    if (prefer_span(p)) return Ordered::fallback;
    if (!facts.lazy && p.rows.empty() && filter.required.byte >= 0)
      return Ordered::first;
    if (facts.head.op == Op::begin || facts.head.op == Op::boundary ||
        filter.prefix || (facts.splits && filter.required.byte >= 0))
      return Ordered::fallback;
    return Ordered::skip;
  }

  bool bidirectional(const Program& p) const {
    if (!facts.compact) return true;
    if (!facts.captured) return false;
    return p.rows.empty() || (facts.cyclic && facts.lazy) ||
           facts.splits * facts.columns >= 64;
  }
};

}  // namespace rexc::detail

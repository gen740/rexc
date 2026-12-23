#pragma once
#include "../base/atomic.hh"
#include "../base/storage.hh"
#include "../engine/bidirectional.hh"
#include "../engine/token_dfa.hh"
#include "../scan/branch_filter.hh"
#include "../scan/byte_witness.hh"
#include "../scan/choice_window.hh"
#include "../scan/delimited.hh"
#include "../scan/edge_scan.hh"
#include "../scan/fixed_mask.hh"
#include "../scan/key_choices.hh"
#include "../scan/keywords.hh"
#include "../scan/ordered_scan.hh"
#include "../scan/required.hh"
#include "routes.hh"

namespace rexc::detail {

// A prefix can advance the start. An interior witness can only reject.
// Both are independent of how a surviving candidate is executed.
struct Prefilter {
  base::Box<SharedPrefix> prefix;
  base::Box<const Required> required;
  int first = -1, second = -1;

  void build(const Program& p) {
    auto op = p.code[p.entry].op;
    if (p.code.size() <= limit && (op == Op::alt || op == Op::byte)) {
      SharedPrefix plan;
      if (plan.collect(p, p.entry)) {
        for (size_t i = 0; i < plan.length; ++i)
          plan.filter.add(static_cast<unsigned char>(plan.text[i]), i);
        prefix = base::make_box<SharedPrefix>(plan);
        return;
      }
    }
    witness(
        p, [&](int id) { return Interval(p.sets[id]); },
        [&](int id) { return p.sets[id]; });
  }

  void witness(const Program& p, auto interval, auto ascii) {
    Required candidate;
    candidate.build(p, interval, ascii);
    if (candidate.byte >= 0) required = base::make_box<Required>(candidate);
  }

  bool possible(View s, size_t start) const {
    return !required || required->possible(s, start);
  }

  size_t next_candidate(View s, size_t start) const {
    if (start > s.size()) return View::npos;
    if (prefix) return prefix->next(s, start);
    return possible(s, start) ? start : View::npos;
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
    if (track) base::fill_n(prev, p.code.size(), 0);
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
    base::Once ready;
    base::Box<Bidirectional> plan;
    bool needs_full = false;
    base::Once full_ready;
    base::Box<Program> full;
  };

  // A small discriminator is independent of linker folding and shared
  // library boundaries. Only destruction needs an indirect call.
  template <class... Plans>
  struct Types {
    template <class T>
    static consteval unsigned char id() {
      static_assert((__is_same(T, Plans) || ...));
      unsigned char i = 0;
      (void)((++i, __is_same(T, Plans)) || ...);
      return i;
    }

    using Drop = void (*)(void*);
    static constexpr Drop drop[] = {
        [](void* p) { base::destroy(static_cast<Plans*>(p)); }...};
  };

  using Plans = Types<FixedMask, KeyChoices, ChoiceWindow, BranchFilter,
                      TokenDfa, Keywords, OrderedScan, Bidirectional, Deferred>;
  void* plan = nullptr;
  unsigned char kind = 0;

 public:
  SearchEngine() = default;
  SearchEngine(const SearchEngine&) = delete;
  SearchEngine& operator=(const SearchEngine&) = delete;

  ~SearchEngine() {
    if (kind) Plans::drop[kind - 1](plan);
  }

  template <class T>
  T* get() const {
    return kind == Plans::id<T>() ? static_cast<T*>(plan) : nullptr;
  }

  template <class T>
  void set(base::Box<T> value) {
    REXC_DETAIL_ASSERT(empty());
    if (value) {
      plan = value.release();
      kind = Plans::id<T>();
    }
  }

  bool empty() const { return !plan; }

  void defer(bool full = false) {
    auto plan = base::make_box<Deferred>();
    plan->needs_full = full;
    set(base::move(plan));
  }

  // A search never reads the full-match table. Build it on a private
  // graph so simultaneous searches can keep using the original program.
  const Program& full_program(const Program& p) const {
    auto d = get<Deferred>();
    if (!d || !d->needs_full) return p;
    d->full_ready.run([&] {
      Compiler compiler{View{}, true};
      compiler.p = p;
      d->full = base::make_box<Program>(compiler.finish());
    });
    return *d->full;
  }

  bool needs_entry() const {
    return !get<TokenDfa>() && !get<Bidirectional>() && !get<Deferred>();
  }

  Bidirectional* scanner(const Program& p) const {
    auto deferred = get<Deferred>();
    if (!deferred) return get<Bidirectional>();
    deferred->ready.run([&] {
      auto plan = base::make_box<Bidirectional>();
      if (plan->build(p)) deferred->plan = base::move(plan);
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
      engine.set(base::make_box<TokenDfa>(base::move(plan)));
  }

  // Share one byte predicate type across all ordered planning sites.
  void ordered(SearchEngine& engine, const Program& p) const {
    ordered(engine, p, [&p](int id) { return p.sets[id]; });
  }

  void ordered(SearchEngine& engine, const Program& p, auto ascii) const {
    OrderedScan plan;
    if (plan.build(p, ascii))
      engine.set(base::make_box<OrderedScan>(base::move(plan)));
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
    if (!facts.lazy && p.rows.empty() && filter.required) return Ordered::first;
    if (facts.head.op == Op::begin || facts.head.op == Op::boundary ||
        filter.prefix || (facts.splits && filter.required))
      return Ordered::fallback;
    return Ordered::skip;
  }

  bool bidirectional(const Program& p) const {
    if (!facts.compact) return true;
    if (!facts.captured) return false;
    return p.rows.empty() || (facts.cyclic && facts.lazy) ||
           facts.splits * facts.columns >= 64;
  }

  static WitnessFacts witness_facts(const auto& plan,
                                    const ByteWitness& witness) {
    return {.captures = plan.program.names.size() != 1,
            .assertions = witness.assertions,
            .unbounded = witness.unbounded,
            .leading_run = witness.leading_run,
            .hot_loop = bool(plan.hot),
            .deterministic_delimiter =
                plan.sequence.valid && plan.sequence.candidate.byte >= 0};
  }

  // Finish every byte plan here, including literal and other early exits
  // that never require full graph analysis. Read only immutable facts.
  static EntryPlan entries(const auto& plan) {
    EntryPlan routes;
    routes.probe = select_probe(plan);
    routes.filter = select_filter(plan, routes.probe);
    routes.range_start = select_range_start(plan, routes);
    return routes;
  }

 private:
  static EntryPlan::Filter select_filter(const auto& plan,
                                         EntryPlan::Probe probe) {
    using Filter = EntryPlan::Filter;
    using Probe = EntryPlan::Probe;
    const auto& p = plan.program;
    // A shared prefix already advances ordered capture searches.
    const bool seeks_prefix = plan.prefilter.prefix && p.names.size() > 1;
    if (probe == Probe::general) {
      if (!plan.engine.empty() && !plan.engine.template get<Keywords>())
        return Filter::none;
    } else if (probe != Probe::ordered || seeks_prefix)
      return Filter::none;
    if (p.straight || !p.min_bytes || p.code.empty() || p.code.size() > limit)
      return Filter::none;
    const auto head = p.code[p.entry];
    const bool heads = head.op == Op::boundary || head.op == Op::save ||
                       head.op == Op::alt ||
                       (head.op == Op::byte && p.code[head.b].op == Op::byte);
    return heads ? Filter::guarded : Filter::witness;
  }

  static EntryPlan::Probe select_probe(const auto& plan) {
    using Probe = EntryPlan::Probe;
    if (plan.separator.byte >= 0) return Probe::separator;
    if (plan.scan != ScanKind::general) return Probe::simple;
    // A native verifier checks a single window. Prefer the selective
    // column for contains() and keep count() on the same sparse iterator.
    if (plan.sparse.ascii >= 0) return Probe::sparse_column;
    if (plan.direct.active || plan.verify_fixed) return Probe::direct;
    if (plan.large && plan.large->dictionary) return Probe::dictionary;
    if (plan.large && !plan.large->failure.empty()) return Probe::literal;
    if (plan.sequence.end_run.length) return Probe::end_run;
    if (plan.window) return Probe::window;
    if (plan.lines.set >= 0) return Probe::lines;
    if (plan.chain) return Probe::chain;
    if (plan.one_pass && plan.one_pass->anchored) return Probe::one_pass;
    if (plan.whole_search && !plan.large) return Probe::whole;
    if (plan.engine.template get<ChoiceWindow>()) return Probe::choice;
    if (plan.engine.template get<BranchFilter>()) return Probe::branch;
    if (plan.engine.template get<OrderedScan>()) return Probe::ordered;
    return Probe::general;
  }

  // An absolute end preceded by a single literal can reject a line
  // before we scan its leading run. No other edge may skip that byte.
  static unsigned char last_literal(const Program& p) {
    if (!p.min_bytes || p.entry < 2 || p.code.size() > limit) return 0;
    auto end = p.code[1], last = p.code[2];
    if (end.op != Op::end || end.a || end.b || last.op != Op::byte ||
        last.b != 1)
      return 0;
    Interval r(p.sets[last.a]);
    if (r.lo != r.hi) return 0;
    for (size_t i = 3; i < p.code.size(); ++i) {
      auto n = p.code[i];
      if (n.b < 2 || ((n.op == Op::alt || n.op == Op::lazy) && n.a < 2))
        return 0;
    }
    return static_cast<unsigned char>(r.lo);
  }

  static EntryPlan::RangeStart select_range_start(const auto& plan,
                                                  EntryPlan& routes) {
    using RangeStart = EntryPlan::RangeStart;
    using Probe = EntryPlan::Probe;
    const auto probe = routes.probe;
    const auto& program = plan.program;
    if (plan.direct.active && (plan.direct.begin || plan.direct.end) &&
        !plan.direct.run && plan.direct.length && program.names.size() == 1)
      return RangeStart::fixed;
    if (plan.scan == ScanKind::edge && (plan.edge->kind == EdgeScan::fixed ||
                                        plan.edge->kind == EdgeScan::anchored))
      return RangeStart::suffix;
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (plan.scan == ScanKind::context) return RangeStart::short_context;
#endif
    if (plan.whole_search) return RangeStart::whole;
    if (plan.compact && plan.scan == ScanKind::general)
      return RangeStart::compact;
    if (program.names.size() == 1 && probe == Probe::simple) {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
      if (is_triple(plan.scan)) return RangeStart::short_literal;
#endif
      if (plan.scan == ScanKind::byte_class) return RangeStart::short_class;
      if (plan.scan == ScanKind::fixed_tail && plan.filter.offset == 1)
        return RangeStart::short_tail;
      if (plan.scan == ScanKind::plain && plan.direct.length)
        return RangeStart::short_literal;
    }
    if (plan.chain && plan.chain->boundary &&
        plan.chain->optional == View::npos &&
        base::none_of(plan.chain->fields.begin(), plan.chain->fields.end(),
                      [](const auto& field) { return field.loop; })) {
      size_t width = 0;
      for (const auto& field : plan.chain->fields) width += field.minimum;
      if (width && width == program.min_bytes) return RangeStart::fixed_boundary;
    }
    if (probe == Probe::dictionary) return RangeStart::dictionary;
    if (plan.fixed_pair && plan.fixed_pair->length == 1 &&
        plan.scan == ScanKind::general)
      return RangeStart::short_pair;
    if (probe == Probe::branch) return RangeStart::branch;
    if (routes.use_witness() || plan.chain) {
      auto head = program.code[program.entry];
      if (head.op == Op::begin && !head.a) {
        auto split = program.code[head.b];
        if (split.op == Op::alt) {
          // Capture tags at the exit of a leading star consume no input.
          auto body = program.code[split.a], next = program.code[split.b];
          while (next.op == Op::save) next = program.code[next.b];
          if (body.op == Op::byte && body.b == head.b && next.op == Op::byte) {
            auto& skip = program.sets[body.a];
            auto& need = program.sets[next.a];
            if (body.a <= UINT16_MAX && next.a <= UINT16_MAX &&
                Candidate::disjoint(skip, need)) {
              routes.leading_skip = body.a;
              routes.leading_need = next.a;
              routes.leading_end = last_literal(program);
              return RangeStart::leading_run;
            }
          }
        }
      }
    }
    if (probe == Probe::ordered && plan.prefilter.required)
      return RangeStart::required;
    return RangeStart::normal;
  }
};

}  // namespace rexc::detail

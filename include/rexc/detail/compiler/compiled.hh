#pragma once
#include "../base/atomic.hh"
#include "../base/storage.hh"
#include "../engine/capture_chain.hh"
#include "../engine/large.hh"
#include "../engine/one_pass.hh"
#include "../engine/run.hh"
#include "../engine/span.hh"
#include "../engine/tagged_rows.hh"
#include "../jit/hot.hh"
#include "../jit/jit.hh"
#include "../jit/tagged.hh"
#include "../scan/byte_witness.hh"
#include "../scan/direct_literal.hh"
#include "../scan/edge_scan.hh"
#include "../scan/fixed_pair.hh"
#include "../scan/scan_alternatives.hh"
#include "../scan/scan_cursor.hh"
#include "../scan/suffix.hh"
#include "../scan/window.hh"
#include "../scan/word_runs.hh"
#include "planner.hh"

namespace rexc::detail {

struct Compiled : Bounds {
  EntryPlan routes;
  ScanKind scan = ScanKind::general;
  bool compact = false, verify_fixed = false;
  bool early_prefix = false, word_prefix = false;
  unsigned char ending_literals = 0;
  mutable base::Once witness_ready, counter_ready;
  // Zero disables this guard. Only anchored plans with proven width
  // can reject a subject before the search machinery runs.
  size_t anchored_width = 0;
  int initial = -1, short_guard = -1;
  Program program;
  base::Text group_names;
  mutable Native native;
#ifdef REXC_DETAIL_NATIVE
  mutable base::Once native_once;
  mutable base::Atomic<bool> pending_native{false};
#endif

  void defer_native([[maybe_unused]] bool enabled) {
#ifdef REXC_DETAIL_NATIVE
    if (enabled) pending_native.store(true, base::relaxed);
#endif
  }

  // Full tests and status queries may request a deferred verifier.
  // Independent search plans never read it during publication.
  const Native& verifier() const {
#ifdef REXC_DETAIL_NATIVE
    if (pending_native.load(base::acquire))
      native_once.run([&] {
        if (auto& full = engine.full_program(program); &full != &program) {
          native.build(full, direct);
        } else if (compact || (window && program.straight)) {
          native.build_predicates(program);
        } else if (program.rows.empty() && !direct.active) {
          // Complete span scanners need no subset table. Construct one
          // privately for the first full test, without mutating the
          // program shared by concurrent searches.
          Compiler compiler{View{}, true};
          compiler.p = program;
          compiler.p.width = 0;
          // The copied graph needs the same end-of-input closure and
          // word context as an eagerly determinized program.
          for (auto n : program.code) {
            compiler.has_boundary |= n.op == Op::boundary;
            if (n.op == Op::begin || n.op == Op::end) {
              compiler.has_anchor = true;
              compiler.line_anchors |= n.a != 0;
            }
          }
          native.build(compiler.finish(), direct);
        } else {
          native.build(program, direct);
        }
        pending_native.store(false, base::release);
      });
#endif
    return native;
  }

  // The anchored path has one predicate per byte. Omit save nodes
  // from the walk and reuse the class scanner's otherwise idle storage.
  bool linear_prefix(View s) const {
    if (s.size() < window->length) return false;
    for (size_t i = 0; i < window->length; ++i)
      if (!program.sets[classes[i]].has(static_cast<unsigned char>(s[i])))
        return false;
    return true;
  }

  size_t native_size() const {
#ifdef REXC_DETAIL_NATIVE
    if (pending_native.load(base::acquire)) return 0;
#endif
    return native.size();
  }

  Direct direct;
  Filter filter;
  SearchEngine engine;
  Prefilter prefilter;
  // Most scans use neither table. Publish the immutable list at compile
  // time and build a search witness only for a general scan that needs it.
  base::Box<const Alternatives> words;
  mutable base::Box<ByteWitness> witness;

  const Alternatives& alternatives() const {
    REXC_DETAIL_ASSERT(scan == ScanKind::choices);
    return *words;
  }

  const ByteWitness& witness_plan() const {
    REXC_DETAIL_ASSERT(scan != ScanKind::choices);
    witness_ready.run([&] {
      if (!witness) witness = base::make_box<ByteWitness>();
      witness->build(program);
    });
    return *witness;
  }

  size_t candidate(View text, bool existence) const {
    if (!routes.use_witness()) return 0;
    if (text.size() < SearchPolicy::witness_min) {
      if (!routes.guard_heads()) return 0;
      if (existence && prefilter.required && prefilter.required->byte < 128 &&
          prefilter.required->other < 0 &&
          text.find(char(prefilter.required->byte)) == View::npos)
        return View::npos;
      if (short_guard >= 0 && text.find(char(short_guard)) == View::npos)
        return View::npos;
      auto start = guard(text, 0);
      if (!existence || start == View::npos) return start;
      const auto& plan = *witness;
      if (plan.continuation.overlaps && plan.continuation.count &&
          !plan.continuation.has_exit(text, start))
        return View::npos;
      if (plan.heads.pairs.gap && plan.byte >= 0 &&
          text.find(char(plan.byte), start) == View::npos)
        return View::npos;
      return start;
    }
    return witness_plan().candidate(program, text, existence);
  }

  size_t guard(View text, size_t pos) const {
    const auto& plan = witness_plan();
    if (plan.skip) return plan.restart(program, text, pos);
    if (plan.heads.pairs.gap) return plan.heads.next(program, text, pos);
    return pos;
  }

  // Compact programs can still require a priority-aware search even
  // when no captures will be read. Share its rows across long queries.
  mutable base::Box<CountDfa> counter;

  template <CountDfa::Query query>
  base::Option<size_t> count_rows(View text, size_t pos) const {
    if (program.code.empty() || pos > text.size() || text.size() - pos < 256)
      return {};
    const auto& plan = witness_plan();
    if (!large) counter_ready.run([&] { counter = base::make_box<CountDfa>(); });
    auto& rows = large ? large->counter : *counter;
    // A failed sparse trial restarts one byte after its candidate.
    // Switch to checking continuations if the cheap pair was too broad.
    size_t previous = View::npos;
    auto seek = [&](size_t start) {
      if constexpr (query == CountDfa::Query::count) {
        auto* prefix = prefilter.prefix.get();
        if (prefix && prefix->lookahead && start && start - 1 == previous)
          return previous = prefix->next(text, start);
      }
      return previous = plan.restart(program, text, start);
    };
    return rows.count<query>(program, text, CountDfa::byte_sets(program), pos,
                             seek, plan.sparse(program));
  }

  base::Box<OnePass> one_pass;
  base::Box<FixedPair> fixed_pair;

  struct AnchoredChain : CaptureChain {
    base::Box<Tagged> native;

    // Only fixed, nonempty chains ending in a word boundary use this
    // check. Keep the lookup off the inlined iterator construction path.
    [[gnu::noinline]] bool accepts_boundary(View s, size_t end) const {
      auto bytes = reinterpret_cast<const unsigned char*>(s.data());
      auto last = bytes[end - 1];
      if (word_table[last] == (end < s.size() && word_table[bytes[end]]) ||
          !fields.back().members.has(last))
        return false;
      // Many lines have a boundary at the right offset but fail early.
      // The fixed-width plan and find_all's length guard cover this field.
      // Bound the extra work for successful matches on wide fields.
      const auto& first = fields.front();
      for (unsigned i = 0; i < base::min(first.minimum, 8u); ++i)
        if (!first.members.has(bytes[i])) return false;
      return true;
    }

    // Tags belong to the invocation, so concurrent calls share only code.
    bool match(View s, size_t count, Capture* out, bool full = false) const {
      if (!native) return CaptureChain::match(s, count, out, full);
      size_t tags[inline_tags];
      if (!native->match(s, tags) || (full && tags[1] != s.size())) return false;
      // Tagged::anchored proves that every capture lies on the main path.
      // Its cursor only advances after a successful bounds check.
      for (size_t i = 0; i < count; ++i) {
        const auto begin = tags[2 * i], end = tags[2 * i + 1];
        REXC_DETAIL_ASSERT(begin <= end && end <= s.size());
        out[i] = View(s.data() + begin, end - begin);
      }
      return true;
    }
  };

  base::Box<AnchoredChain> chain;
  base::Box<WordChoices> word_choices;
  SparseColumn sparse;

  Bidirectional* scanner() const { return engine.scanner(program); }

  base::Option<SpanPlan::Recipe> universal;

  bool rejects(View text, size_t start) const {
    return text.size() > maximum_width ||
           (anchored_width && (start || text.size() < anchored_width ||
                               (initial >= 0 && text.front() != char(initial))));
  }

  void match_end(View text, bool search, size_t start, Capture* out) const {
    sequence.end_run.match(program, text, search, start, out,
                           View(literal.bytes, ending_literals));
  }

  size_t empty_after = 0;

  DirectLiteral literal;
  // Only scanners that index a byte table need the expanded alphabet.
  base::Box<unsigned char[]> classes;

  unsigned char* class_table() {
    if (!classes) classes = base::uninitialized<unsigned char[]>(256);
    return classes.get();
  }

  size_t run_max = 0;

  Capture counted(View s, Mode mode, size_t start) const {
    auto minimum = program.min_bytes;
    if (whole_search) {
      if (start || s.size() < minimum || s.size() > run_max) return {};
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
      if (minimum >= 16 && run.vector_test(s)) return s;
#endif
      mode = Mode::full;
    }
    if (mode == Mode::full && s.size() > run_max) return {};
    while (start <= s.size() && s.size() - start >= minimum) {
      if (mode == Mode::search && minimum >= 4) {
        size_t i = start + minimum;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
        if (minimum >= 32 && run.vector_test(s.substr(start, minimum)))
          i = start;
#endif
        while (i > start && classes[static_cast<unsigned char>(s[i - 1])]) --i;
        if (i > start) {
          start = i;
          continue;
        }
      }
      size_t end = start + (mode == Mode::search && minimum >= 4 ? minimum : 0),
             limit = start + base::min(run_max, s.size() - start);
      while (end < limit && classes[static_cast<unsigned char>(s[end])]) ++end;
      if (end - start >= minimum && (mode != Mode::full || end == s.size()))
        return s.substr(start, end - start);
      if (mode != Mode::search || end == s.size()) break;
      start = end + 1;
    }
    return {};
  }

  [[gnu::noinline]] Capture scan_fixed_tail(View s, size_t start) const {
    // The singleton fixes the start. Bits 0 and 1 describe the
    // first predicate and the intervening repeated class.
    if (s.size() - start < program.length) return {};
    // A rejected tail can align only with a predicate that accepts
    // it. Skip the whole window when even the head excludes it.
    const auto accepts = classes[filter.byte];
    const size_t step = accepts & 2 ? 1 : program.length - (accepts & 1);
    for (size_t i = start + filter.offset; i < s.size(); i += step) {
      i = next_tail(s, i, char(filter.byte), step);
      if (i == View::npos) break;
      const auto first = i - filter.offset;
      if (filter.offset > 1 &&
          !(classes[static_cast<unsigned char>(s[i - 1])] & 2)) {
        i = skip_bad_pair(s, i, step);
        continue;
      }
      if (!(classes[static_cast<unsigned char>(s[first])] & 1)) continue;
      auto j = first + 1;
      if (i - j >= class_packet_size) {
        auto id = program.code[program.code[program.entry].b].a;
        if (all_in_class(s.data() + j, i - j, program.sets[id]))
          return s.substr(first, program.length);
        continue;
      }
      while (j < i && (classes[static_cast<unsigned char>(s[j])] & 2)) ++j;
      if (j == i) return s.substr(first, program.length);
    }
    return {};
  }

  Capture scan_simple(View s, size_t start) const {
    LiteralCursor cursor;
    return scan_simple<false>(s, start, cursor);
  }

  [[gnu::always_inline]] Capture next_triple(View s, size_t start,
                                             LiteralCursor& cursor) const {
    auto at = scan == ScanKind::folded_triple
                  ? cursor.next<true>(s, start, literal.bytes)
                  : cursor.next(s, start, literal.bytes);
    if (at == View::npos) return {};
    return View(s.data() + at, 3);
  }

  // One-shot searches and iteration share the same kernel selection.
  // Only resumed scans can reuse a lane mask or skip a known separator.
  template <bool Resume>
  Capture scan_simple(View s, size_t start, LiteralCursor& cursor) const {
    if (start >= s.size()) {
      if (start == s.size() && scan == ScanKind::optional_run)
        return s.substr(start);
      return {};
    }
    switch (scan) {
      case ScanKind::optional_run:
        return optional_run.next(s, start, program.sets[optional_run.set],
                                 cursor.resume);
      case ScanKind::general:
        REXC_DETAIL_ASSERT(false && "general plan needs a verifier");
        return {};
      case ScanKind::context:
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
        return literal.context(s, start, cursor, classes.get());
#else
        return {};
#endif
      case ScanKind::pair: {
#ifdef REXC_DETAIL_AVX2
        View word(literal.bytes, direct.length);
        auto pos = cursor.pair(s, start, word, filter.gap);
        if (pos != View::npos) return s.substr(pos, word.size());
#endif
        return {};
      }
      case ScanKind::triple:
      case ScanKind::frequent_triple:
        if constexpr (!Resume) return literal_search(s, start);
        [[fallthrough]];
      case ScanKind::folded_triple:
        return next_triple(s, start, cursor);
      case ScanKind::plain:
        return literal_search(s, start);
      case ScanKind::counted:
        return counted(s, Mode::search, start);
      case ScanKind::run: {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
        if constexpr (Resume) {
          if (run.head >= 0 && program.minimum == 1) {
            struct RunMask {
              const unsigned char* masks;
              const Bits& members;

              bool has(unsigned char c) const { return members.has(c); }
            };

            auto hit =
                cursor.run(s, start, RunMask{run.masks, program.sets[run.tail]});
            if (hit.empty()) return {};
            return hit;
          }
        }
#endif
        Capture result;
        scan_run(program, s, Mode::search, start, &result);
        return result;
      }
      case ScanKind::byte_class: {
        auto pos = run.locate(program, s, start);
        if (pos == View::npos) return {};
        return s.substr(pos, 1);
      }
      case ScanKind::keyed:
        if (fixed_pair)
          return fixed_pair->search(program, classes.get(), s.substr(start));
        return engine.get<KeyChoices>()->search(program, s, start);
      case ScanKind::choices: {
        auto hit = alternatives().search(s, start);
        if (hit.empty()) return {};
        return hit;
      }
      case ScanKind::ending:
        if (suffix->length != 3) {
          auto hit = suffix->search(program, s, start, &cursor);
          return hit.empty() ? Capture{} : Capture(hit);
        }
        return suffix->ending(s, start, cursor, classes.get());
      case ScanKind::fixed_tail:
        return scan_fixed_tail(s, start);
      case ScanKind::masked:
        return engine.get<FixedMask>()->search(s, start);
      case ScanKind::edge:
        if (edge->kind == EdgeScan::separated) {
          // A [^B]* B | B. A closing delimiter is a complete match on
          // its own. An opening delimiter consumes through the next B.
          auto pos = cursor.delimiter<true>(s, start, edge->head, edge->tail);
          if (pos == View::npos) return {};
          if (s[pos] == char(edge->tail)) return s.substr(pos, 1);
          auto end = s.find(char(edge->tail), pos + 1);
          if (end == View::npos) return {};
          return s.substr(pos, end + 1 - pos);
        }
        if constexpr (Resume) {
          if (edge->kind == EdgeScan::fallback_run)
            return edge->greedy(program, s, start, cursor.resume);
        }
        if (edge->kind == EdgeScan::records)
          return edge->record_search(s, start, classes.get());
        return edge->search(program, s, start);
      case ScanKind::fields: {
        auto hit = delimited->search(program, s, start, classes.get());
        if (hit.empty()) return {};
        return hit;
      }
    }
    return {};
  }

  Capture literal_search(View s, size_t start) const {
    return literal.search(s, start, direct.length, filter,
                          scan == ScanKind::frequent_triple);
  }

  ClassRun run;
  base::Box<const Window> window;
  base::Box<const Delimited> delimited;
  Sequence sequence;
  Separator separator;
  base::Box<const Suffix> suffix;
  base::Box<const EdgeScan> edge;
  OptionalRun optional_run;
  Direct::Offsets offsets{};

  base::Box<LargePlan> large;
  base::Box<Tagged> tagged;
  base::Box<HotLoops> hot;
  base::Box<const SpanPlan> spans;
  base::Box<const SpanPlan::Cycle> literal_cycle;
  DeferredRows<ByteRows> capture_rows;

  bool untagged_count() const {
    if (routes.probe != EntryPlan::Probe::general || !program.min_bytes ||
        program.straight || program.code.empty() || program.code.size() > limit)
      return false;
    if (!engine.needs_entry()) return !engine.get<TokenDfa>();
    if ((!tagged && !(sequence.valid && sequence.grouped)) ||
        sequence.candidate.byte >= 0)
      return false;
    auto first = program.code[program.entry];
    if (first.op != Op::byte) return false;
    auto second = program.code[first.b];
    return second.op == Op::alt || second.op == Op::lazy;
  }

  // The ordered rows may also settle a Boolean search. Keep the same
  // eligibility checks for both callers. DeferredRows validates program
  // size, nullable exits and the number of live capture registers.
  bool row_match(View s, Mode mode, size_t start, Capture* out) const {
    // A branch filter or a shared prefix can skip directly to each
    // candidate. Running tagged rows first would walk all intervening
    // bytes again on every range increment.
    if (mode == Mode::search &&
        (routes.probe == EntryPlan::Probe::branch ||
         routes.probe == EntryPlan::Probe::choice || prefilter.prefix))
      return false;
    // A recipe for a complete span cannot settle an unanchored
    // candidate. Keep the ordered capture path available in that mode.
    bool whole = mode == Mode::full;
    return program.names.size() > 1 && s.size() - start >= 512 &&
           (!one_pass || one_pass->speculative ||
            (!whole && !one_pass->anchored)) &&
           (!whole || !spans) && !sequence.valid && !tagged &&
           capture_rows.run(program, s, mode, start, out);
  }

  base::Option<bool> row_probe(View s, size_t start) const {
    Capture out[inline_slots];
    if (row_match(s, Mode::search, start, out)) return bool(out[0]);
    return {};
  }

  template <class Trace>
  [[gnu::noinline]] void simulate(View s, Mode mode, size_t start, Capture* out,
                                  base::Vec<size_t>* reuse, Trace trace) const {
    auto candidate = sequence.candidate;
    if (mode == Mode::search && start < s.size() && s.size() - start >= 512 &&
        !candidate.anchored && candidate.byte < 0 && program.names.size() == 1) {
      trace("lazy DFA");
      LazySearch::Resume resume;
      if (hot ? LazySearch::search(program, s, start, out, hot.get(), &resume)
              : LazySearch::search<decltype(nullptr)>(program, s, start, out,
                                                      nullptr, &resume))
        return;
      trace("Thompson NFA");
      return simulate_threads(s, mode, start, out, reuse, &resume);
    }
    trace("Thompson NFA");
    simulate_threads(s, mode, start, out, reuse, nullptr);
  }

  void simulate_threads(View s, Mode mode, size_t start, Capture* out,
                        base::Vec<size_t>* reuse,
                        const LazySearch::Resume* resume) const {
    size_t words = bank_words(program.code.size(), program.names.size());
    size_t small[512];
    base::Vec<size_t> local;
    auto scratch = small;
    if (words > base::size(small)) {
      auto& storage = reuse ? *reuse : local;
      storage.resize(words);
      scratch = storage.data();
    }
    execute<true>(program, s, mode, start, scratch, out, sequence.candidate,
                  resume);
  }

  // Generated code and lookup tables are immutable. Only the caller owns
  // capture offsets. On budget exhaustion resume at the next untried start.
  template <bool Groups = true>
  bool tagged_match(View s, Mode mode, size_t& start, Capture* out,
                    size_t& budget) const {
    if (start > s.size()) return true;
    size_t tags[inline_tags];
    while (start <= s.size()) {
      if (mode == Mode::search) {
        start = sequence.locate(program, s, start);
        if (start == View::npos) return true;
      }
      if (tagged->match(s.substr(start), tags)) {
        if (mode == Mode::full && tags[1] != s.size()) return true;
        for (size_t i = 0; i < (Groups ? program.names.size() : 1); ++i)
          out[i] = s.substr(start + tags[2 * i], tags[2 * i + 1] - tags[2 * i]);
        return true;
      }
      if (mode != Mode::search || start == s.size()) return true;
      start = sequence.candidate.after_failure(program, s, start);
      if (tags[1] > budget) return false;
      budget -= tags[1];
    }
    return true;
  }

  bool literal_list(View s) {
    if (!Alternatives::candidate(s)) return false;
    auto candidate = base::make_box<Alternatives>();
    auto minimum = candidate->parse(s);
    if (!minimum) return false;
    words = base::move(candidate);
    scan = ScanKind::choices;
    program.min_bytes = minimum;
    return true;
  }

  explicit Compiled(View s, bool native_enabled, Error* error = nullptr) {
    compile(s, native_enabled, error);
    if (error && error->detail.data()) return;
    if (program.names.captures()) program.names.retain(s, group_names);
    if (scan == ScanKind::edge && edge->kind == EdgeScan::records)
      edge->classify(program, class_table());
    routes = Planner::entries(*this);
    if (routes.use_witness()) {
      // A regular search must not allocate on its first candidate. Other
      // users of the witness (such as deferred counters) have their own
      // first-use allocation budget.
      witness = base::make_box<ByteWitness>();
      auto head = program.code[program.entry];
      if (head.op == Op::begin && !head.a) {
        auto n = program.code[head.b];
        if (n.op == Op::byte) {
          Interval r(program.sets[n.a]);
          if (r.lo == r.hi) {
            anchored_width = program.min_bytes;
            initial = r.lo;
          }
        }
      }
      // An initial literal shared across both arms lets short misses
      // avoid constructing or consulting the general witness.
      auto first = head.op == Op::boundary ? program.code[head.b] : head;
      if (first.op == Op::alt) {
        auto a = program.code[first.a], b = program.code[first.b];
        if (a.op == Op::byte && b.op == Op::byte && a.a == b.a) first = a;
      }
      if (first.op == Op::byte) {
        Interval r(program.sets[first.a]);
        if (r.lo == r.hi) short_guard = r.lo;
      }
    }
  }

  bool try_direct(View s) {
    // Literal bytes have no groups or quantifiers. Avoid constructing a
    // parser (and copying its empty name table) for this common case.
    if (!s.empty() && s.size() <= Direct::capacity &&
        base::all_of(s.begin(), s.end(),
                     [](unsigned char c) { return ordinary_byte[c]; })) {
      for (unsigned char c : s) {
        filter.add(c, direct.length);
        direct.ranges[direct.length++] = {c, c};
      }
      direct.finish_filter(filter);
      direct.active = true;
      program.length = direct.length;
      scan = literal.prepare(direct, filter, 1);
      return true;
    }
    // A terminal unbounded repeat can be direct only for one atom.
    // A multi-byte spelling of that atom is an escape or a bracket class.
    if (s.size() > 2 && (s.back() == '*' || s.back() == '+') &&
        s.front() != '\\' && s[s.size() - 2] != ']' && s[s.size() - 2] != '\\')
      return false;
    // Bound the speculative parser to the general tree budget even
    // when a source byte contributes two nodes.
    // Direct::parse cannot represent a newline-excluding dot or an
    // optional atom. Leave escaped question marks to the parser.
    if (s.size() > 120 || s.starts_with("(?i)") || s.starts_with(".") ||
        (s.size() > 1 && s.back() == '?' && s[s.size() - 2] != '\\'))
      return false;
    Error probe{};
    Compiler cursor{s, true, &probe};
    if (!direct.parse(cursor, filter, offsets) || cursor.failed()) {
      filter = {};
      return false;
    }
    program.names = base::move(cursor.p.names);
    program.length = direct.length;
    if (direct.begin && direct.length) {
      anchored_width = direct.length;
      if (!filter.offset) initial = filter.byte;
    }
    scan = literal.prepare(direct, filter, program.names.size());
    return true;
  }

  // Exactly one instruction per byte plus accept excludes assertions
  // and captures. The compact verifier and the JIT share this proof.
  bool plan_straight_bytes(Program& p, bool native_enabled) {
    if (!p.straight || p.names.size() != 1 || !p.length || p.length > 127 ||
        p.code.size() != p.length + 1)
      return false;
    program = base::move(p);
    compact = true;
    if (program.length >= 3 && program.length <= 8) {
      auto f = fixed_filter(program);
      if (f.gap && !f.fold) {
        filter = f;
        for (int pc = program.entry; pc; pc = program.code[pc].b)
          if (program.code[pc].op != Op::byte)
            ::rexc::detail::invalid({0, "invalid straight predicate"});
        return true;
      }
    }
    // Other untagged straight programs can use the same predicates
    // for both the native verifier and the portable fallback.
    plan_table(false);
    if (native_enabled) {
#ifdef REXC_DETAIL_NATIVE
      if (scan == ScanKind::byte_class || scan == ScanKind::fixed_tail ||
          sparse.ascii >= 0) {
        defer_native(true);
        return true;
      }
#endif
      native.build_predicates(program);
      verify_fixed = native.get() != nullptr;
    }
    return true;
  }

  void compile(View s, bool native_enabled, Error* error) {
    // A raw literal needs no graph expansion. Keep one search plan even
    // when its byte length exceeds the instruction budget.
    if (s.size() >= limit &&
        s.find_first_of(R"(\.[]()|^$*+?{})") == View::npos) {
      large = base::make_box<LargePlan>(s);
      program.length = s.size();
      if (native_enabled) native.build(program, direct);
      return;
    }
    if (s.size() >= 64) {
      if (auto words = Dictionary::parse(s)) {
        large = base::make_box<LargePlan>(base::move(words));
        return;
      }
    }
    if (literal_list(s)) return;
    // An unescaped trailing word boundary needs context. Avoid a
    // speculative parse, leaving ambiguous backslashes to the parser.
    const bool boundary =
        s.ends_with(R"(\b)") && (s.size() == 2 || s[s.size() - 3] != '\\');
    if (!boundary && try_direct(s)) {
      // Literal and class scanners already know the exact span. Only a
      // full test or an explicit JIT query needs executable memory.
      if (scan != ScanKind::general || direct.run || !direct.length)
        defer_native(native_enabled);
      else if (native_enabled)
        native.build(program, direct);
      return;
    }
    Compiler parser{s, true, error};
    base::Option<Compiler::SetCache> sets;
    // A long literal run can contribute one predicate per source byte.
    // Switch to hashing before linear deduplication dominates lowering.
    if (s.size() >= 24) parser.cache = &sets.emplace();
    parser.parse_tree();
    if (parser.failed()) return;
    if (auto repeat = parser.lower_counted(1)) {
      program = base::move(parser.p);
      auto& set = program.sets[repeat->set];
      if (repeat->minimum >= (repeat->whole ? 16u : 32u))
        for (int i = 0; i < 128; ++i)
          if (set.has(i)) run.masks[i & 15] |= 1 << (i >> 4);
      run_max = repeat->maximum;
      if (repeat->whole) {
        whole_search = true;
        anchored_width = repeat->minimum;
        maximum_width = run_max;
      }
      select_class(ScanKind::counted, set);
      if (native_enabled) native.build(program, direct);
      return;
    }
    parser.lower_tree();
    if (parser.failed()) return;
    empty_after = parser.empty_after;
    if (empty_after) {
      optional_run = OptionalRun(parser.p);
      if (optional_run.set >= 0) {
        program = base::move(parser.p);
        scan = ScanKind::optional_run;
        return;
      }
    }
    // A nonempty greedy class run has one maximal span at every start.
    // ClassRun retains the SIMD verifier without building a DFA.
    if (parser.p.run_set >= 0 && parser.p.minimum) {
      program = base::move(parser.p);
      run = ClassRun(program);
      scan = ScanKind::run;
      if (native_enabled) plan_native();
      return;
    }
    if (plan_straight_bytes(parser.p, native_enabled)) return;
    // A fixed suffix at the absolute end has a single candidate. The
    // edge scanner can also recover a preceding greedy class run.
    if (parser.has_anchor && !parser.line_anchors &&
        parser.p.names.size() == 1 &&
        (parser.p.straight || parser.p.code[parser.p.entry].op == Op::alt)) {
      EdgeScan candidate;
      candidate.build(parser.p);
      if (candidate.kind == EdgeScan::fixed ||
          candidate.kind == EdgeScan::anchored) {
        program = base::move(parser.p);
        edge = base::make_box<EdgeScan>(candidate);
        scan = ScanKind::edge;
        defer_native(native_enabled);
        return;
      }
    }
    if (parser.has_anchor && !parser.line_anchors && !parser.has_boundary &&
        parser.p.straight && parser.p.names.size() > 1 &&
        parser.p.length <= 127 && parser.p.sets.size() <= 256 &&
        parser.p.code[parser.p.entry].op == Op::begin) {
      Window fixed(parser.p, true);
      if (fixed.length) {
        program = base::move(parser.p);
        window = base::make_box<Window>(fixed);
        int offset = 0;
        auto* ids = class_table();
        for (int pc = program.entry; pc; pc = program.code[pc].b) {
          auto n = program.code[pc];
          if (n.op == Op::byte) ids[offset++] = static_cast<unsigned char>(n.a);
        }
        anchored_width = window->length;
        if (!window->filter.offset) initial = window->filter.byte;
        defer_native(native_enabled);
        return;
      }
    }
    if (parser.has_anchor && !parser.line_anchors && !parser.p.straight) {
      auto& ending = sequence.end_run;
      ending.build(parser.p);
      if (ending.length) {
        program = base::move(parser.p);
        // Coalesce the literal suffix of the fixed part. The end run
        // and the ordinary literal scanner never use this storage together.
        if (size_t(ending.length) <= sizeof(literal.bytes)) {
          for (int pc = ending.first; program.code[pc].op == Op::byte;
               pc = program.code[pc].b) {
            Interval r(program.sets[program.code[pc].a]);
            if (r.lo != r.hi)
              ending_literals = 0;
            else
              literal.bytes[ending_literals++] = char(r.lo);
          }
        }
        if (ending.first != program.entry) {
          whole_search = program.names.size() == 1;
          anchored_width = ending.length;
          Interval range(program.sets[program.code[ending.first].a]);
          if (range.lo == range.hi) initial = range.lo;
        }
        return;
      }
    }
    if (parser.has_boundary && parser.p.min_bytes &&
        parser.p.code[parser.p.entry].op == Op::boundary &&
        plan_boundary(parser.p)) {
      program = base::move(parser.p);
      defer_native(native_enabled);
      return;
    }
    if (parser.has_anchor &&
        plan_anchored(parser.p, native_enabled && !parser.has_boundary)) {
      program = base::move(parser.p);
      return;
    }
    // Wide anchored captures cannot use the inline chain. If lookahead
    // proves every choice, the one-pass machine is a complete verifier.
    // Avoid building a second, untagged automaton for the same language.
    if (parser.p.names.size() > inline_slots && parser.has_anchor &&
        !parser.p.straight) {
      OnePass plan;
      if (plan.build(parser.p, true, native_enabled) && !plan.speculative) {
        one_pass = base::make_box<OnePass>(base::move(plan));
        program = base::move(parser.p);
        if (!one_pass->native) defer_native(native_enabled);
        return;
      }
    }
    if (plan_choices(parser)) {
      program = base::move(parser.p);
      return;
    }
    // Short pairs and complete captured branches already have ordered
    // search verifiers. Only a full test needs their subset table.
    if ((fixed_pair && fixed_pair->length == 1) ||
        (parser.p.names.size() > 1 && !parser.has_anchor &&
         !parser.has_boundary && plan_branches(parser.p, parser.p.entry))) {
      program = base::move(parser.p);
      defer_native(native_enabled);
      return;
    }
    const Analysis facts(parser.p);
    const Planner planner{facts};
    if (!facts.captured && !parser.line_anchors && facts.compact &&
        parser.p.min_bytes && facts.splits &&
        (!parser.has_anchor || facts.head.op == Op::alt) &&
        plan_delimited(parser.p, facts)) {
      program = base::move(parser.p);
      if (native_enabled) plan_native();
      return;
    }
    static_cast<Bounds&>(*this) = facts.bounds;
    prefilter.first = facts.first;
    prefilter.second = facts.second;
    EdgeScan records;
    bool chunks = parser.p.names.size() == 1 && records.chunks(parser);
    if (chunks) edge = base::make_box<EdgeScan>(records);
    const auto& graph = parser.p;
    // A sequence with disjoint run exits and a proven delimiter has
    // its own bounded search, prefix and capture paths. Only test() may
    // need a separate Boolean table.
    if (!chunks && facts.compact && facts.cyclic && !parser.has_anchor &&
        (!parser.has_boundary || facts.head.op == Op::boundary) &&
        graph.names.size() <= inline_slots && !facts.lazy && engine.empty()) {
      Sequence plan(graph);
      if (plan.valid && (plan.separated.right || (plan.candidate.first >= 0 &&
                                                  plan.candidate.byte >= 0))) {
        program = base::move(parser.p);
        sequence = plan;
        plan_table(native_enabled);
        return;
      }
    }
    // A proven separator answers contains() without building any rows.
    // Keep the ordered extractor for captures. Falling through to the
    // span DFA here would replay the NFA for every captured match.
    if (facts.captured && facts.cyclic && !facts.lazy && !chunks &&
        !parser.has_anchor && !parser.has_boundary && !graph.straight &&
        facts.compact && graph.min_bytes && engine.empty() &&
        graph.names.size() <= inline_slots) {
      Separator candidate;
      candidate.build(graph);
      if (candidate.byte >= 0) {
        program = base::move(parser.p);
        separator = candidate;
        prefilter.build(program);
        planner.ordered(engine, program);
        if (engine.empty()) engine.defer();
        defer_native(native_enabled);
        return;
      }
    }
    if (!chunks && !parser.has_anchor && !parser.has_boundary &&
        engine.empty() && planner.prefer_lazy_pair(graph)) {
      program = base::move(parser.p);
      engine.defer(/*full=*/true);
      defer_native(native_enabled);
      return;
    }
    if (engine.empty() && planner.prefer_ordered(parser.has_boundary))
      planner.ordered(engine, graph);
    // A captured run before a word assertion may be empty. Once the
    // mandatory word has been found, keep the registers of the ordered
    // walker instead of materializing the full Thompson frontier.
    if (engine.empty() && facts.compact && facts.captured &&
        parser.has_boundary && graph.min_bytes &&
        Delimited::star(graph, facts.entry) >= 0)
      planner.ordered(engine, graph);
#ifdef REXC_DETAIL_NATIVE
    // A bounded whole match can reject impossible widths immediately.
    // For lazy cycles, retain the DFA while all possible split paths
    // fit in the span extractor. Wider graphs already use ordered search.
    if (native_enabled && !chunks && engine.empty() && facts.captured &&
        facts.compact && graph.names.size() <= inline_slots && !graph.straight &&
        (maximum_width != View::npos ||
         (facts.cyclic && facts.lazy && facts.splits >= SpanPlan::threads &&
          graph.min_bytes && !parser.has_anchor && !parser.has_boundary))) {
      if (maximum_width != View::npos) anchored_width = graph.min_bytes;
      program = base::move(parser.p);
      plan_search(planner, parser.has_boundary, parser.has_anchor, chunks,
                  native_enabled);
      plan_table(native_enabled);
      return;
    }
    // The lazy walker only needs the byte partition. A full transition
    // table can be much larger than the graph for a loop with a long
    // literal suffix. Leave that table to the full-test verifier.
    if (native_enabled && !chunks && engine.empty() && !facts.captured &&
        !parser.has_anchor && !parser.has_boundary && facts.compact &&
        facts.cyclic && facts.head.op == Op::byte &&
        (graph.length + 2) * facts.columns > limit) {
      int reps[256];
      parser.classify(reps);
      if (graph.width <= 64) {
        program = base::move(parser.p);
        plan_table(true);
        return;
      }
      parser.p.width = 0;
    }
#endif
    // finish() appends DFA rows and columns, preserving the lowered
    // instruction and predicate indices used by the verifier.
    program = (planner.prefer_tagged(graph) || engine.get<OrderedScan>())
                  ? base::move(parser.p)
                  : parser.finish();
    if (chunks && scan == ScanKind::general) scan = ScanKind::edge;
    plan_search(planner, parser.has_boundary, parser.has_anchor, chunks,
                native_enabled);
    if (program.rows.empty()) {
      large = base::make_box<LargePlan>(program, engine.needs_entry());
      if (native_enabled) native.build(program, direct);
      return;
    }
    plan_table(native_enabled);
  }

  bool plan_literals(const Program& p) {
    Alternatives candidate(p);
    if (!candidate.count) return false;
    words = base::make_box<Alternatives>(candidate);
    scan = ScanKind::choices;
    return true;
  }

  // Complete keyed branches already verify every prefix, gap and tail
  // in priority order. They need no second automaton for full matches.
  bool plan_choices(const Compiler& parser) {
    const auto& p = parser.p;
    if (p.names.size() == 2 && p.code[p.entry].op != Op::save) {
      ChoiceWindow w;
      if (!w.build(p)) return false;
      engine.set(base::make_box<ChoiceWindow>(base::move(w)));
      return true;
    }
    if (p.names.size() != 1) return false;
    // Repeats also lower to splits. Avoid constructing a literal list
    // for every expression with a loop after a fixed prefix.
    if (p.code[p.entry].op != Op::alt)
      return parser.has_alternation && Alternatives::can_expand(p) &&
             plan_literals(p);
    KeyChoices plan;
    const bool keyed = plan.collect(p, p.entry) && plan.within_budget();
    const bool complete = keyed && plan.standalone();
    if (!complete) {
      if (p.code.size() > limit) return false;
      if (plan_literals(p)) return true;
      FixedPair pair;
      if (pair.build(p)) {
        if (pair.length == 2) pair.classify(p, class_table());
        fixed_pair = base::make_box<FixedPair>(pair);
      }
    }
    if (!keyed) return false;
    plan.refine(p);
    scan = ScanKind::keyed;
    engine.set(base::make_box<KeyChoices>(plan));
    return true;
  }

  bool plan_branches(const Program& p, int entry) {
    BranchFilter plan;
    if (!plan.build(p, entry)) return false;
    if (p.min_bytes > 16) plan.prepare_run(p);
    engine.set(base::make_box<BranchFilter>(plan));
    return true;
  }

  void plan_search(const Planner& planner, bool boundary, bool anchor,
                   bool chunks, bool native_enabled) {
    const auto& facts = planner.facts;
    early_prefix = !anchor && !program.rows.empty() && !program.straight &&
                   program.min_bytes && program.min_bytes <= 8;
    word_prefix = boundary;
    if (facts.captured && facts.cyclic && program.code.size() <= 64) {
      auto cycle = SpanPlan::cycle(program, [&](int set) {
        Interval r(program.sets[set]);
        return r.lo == r.hi ? unsigned(r.lo) : ~0u;
      });
      if (cycle) literal_cycle = base::make_box<SpanPlan::Cycle>(*cycle);
    }
    if (!program.straight && program.names.size() > 1 &&
        program.code[program.entry].op == Op::begin) {
      OnePass plan;
      if (plan.build(program, true, native_enabled))
        one_pass = base::make_box<OnePass>(base::move(plan));
    }
    planner.select(
        engine, program, boundary, [&](int id) { return program.sets[id]; },
        [&]() -> const auto& { return program.sets; }, false);
    universal = SpanPlan::universal(program);
    // Retry a captured branch only if analysis skipped leading saves
    // or assertions prevented the early attempt.
    const bool try_branches =
        facts.captured ? anchor || boundary || facts.entry != program.entry
                       : scan != ScanKind::choices;
    if (engine.empty() && try_branches) plan_branches(program, facts.entry);
    if (engine.empty() && !one_pass && facts.captured && !program.straight)
      prefilter.build(program);
    bool prefix_pair = false;
    if (facts.alternatives() && scan == ScanKind::general && engine.empty()) {
      TripleKeys pair;
      prefix_pair = pair.add(program, facts.head.a, 0) &&
                    pair.add(program, facts.head.b, 1);
    }
    if (!engine.empty() || one_pass) return;
    auto order = planner.extraction(program, prefilter);
    if (order == Planner::Ordered::first) planner.ordered(engine, program);
    if (!chunks && program.min_bytes && !program.straight && engine.empty() &&
        !prefilter.prefix && !universal &&
        (prefix_pair || planner.bidirectional(program))) {
      // A nonempty graph without assertions can always start a span
      // search. Defer its DFA tables even when a separate one-pass
      // extractor is needed for captures or full matches.
      if (!boundary && !anchor) {
        engine.defer();
      } else if (auto plan = base::make_box<Bidirectional>();
                 plan->build(program)) {
        engine.set(base::move(plan));
      }
      if (facts.captured && !engine.empty()) {
        OnePass extract;
        if (extract.build(program, false))
          one_pass = base::make_box<OnePass>(base::move(extract));
      }
    }
    if (engine.empty() && order == Planner::Ordered::fallback)
      planner.ordered(engine, program);
  }

  void select_class(ScanKind kind, const Bits& set) {
    set.expand(class_table());
    scan = kind;
  }

  void select_suffix(const Program& p) {
    scan = ScanKind::ending;
    if (suffix->length == 3) suffix->classify(p, class_table());
  }

  void plan_sequence() {
    if (!sequence.valid) sequence = Sequence(program);
    separator.build(program);
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (literal.build_context(program, sequence)) {
      const auto& c = sequence.candidate;
      Bits::expand_flags(class_table(), program.sets[c.first],
                         program.sets[c.second]);
      scan = ScanKind::context;
    }
#endif
    if (sequence.valid) return;

    if (Suffix tail(program); tail.length) {
      suffix = base::make_box<Suffix>(tail);
      if (tail.length == 3) select_suffix(program);
      return;
    }
    if (Window fixed(program); fixed.length) {
      window = base::make_box<Window>(fixed);
      if (fixed.anchored) {
        anchored_width = fixed.length;
        if (!fixed.filter.offset) initial = fixed.filter.byte;
      }
    } else if (program.names.size() > 1) {
      SpanPlan plan(program);
      if (plan.kind != SpanPlan::fallback)
        spans = base::make_box<SpanPlan>(plan);
    }
    if (Delimited fields(program); fields.length) {
      delimited = base::make_box<Delimited>(fields);
      if (fields.rest >= 0)
        select_class(ScanKind::fields, program.sets[fields.rest]);
    }
  }

  void plan_straight() {
    filter = fixed_filter(program);
    if (program.names.size() == 1 && program.code.size() == 4 &&
        program.length == 3 && filter.fold) {
      size_t n = 0;
      for (int pc = program.entry; pc; pc = program.code[pc].b) {
        Starts pair(program.sets[program.code[pc].a]);
        if (pair.a < 'A' || pair.a > 'Z' || pair.b != pair.a + 32) break;
        literal.bytes[n++] = char(pair.b);
      }
      if (n == 3) scan = ScanKind::folded_triple;
    }
    if (program.length >= 4 && program.length <= 64 && filter.byte < 0 &&
        scan == ScanKind::general && engine.empty() &&
        program.names.size() == 1) {
      auto plan = base::make_box<FixedMask>();
      if (plan->build(program, [&](int id) { return program.sets[id]; }, 256)) {
        engine.set(base::move(plan));
        scan = ScanKind::masked;
      }
    }
    auto first = program.code[program.entry];
    if (compact && program.length >= 2 && filter.byte >= 0 &&
        filter.offset == program.length - 1 && !filter.fold) {
      const auto middle = program.code[first.b].a;
      int pc = first.b;
      while (program.code[pc].b && program.code[pc].a == middle)
        pc = program.code[pc].b;
      if (!program.code[pc].b) {
        Bits::expand_flags(class_table(), program.sets[first.a],
                           program.sets[middle]);
        scan = ScanKind::fixed_tail;
        // The tail is already a singleton and the intermediate class
        // has been checked. Reuse that proof for the sparse verifier.
        if (program.length > 64 && filter.byte < 128) {
          sparse.ascii = filter.byte;
          sparse.column = filter.offset;
          sparse.middle = middle;
          sparse.last = program.code[pc].a;
        }
      }
    }
    if (scan != ScanKind::fixed_tail || filter.byte >= 128)
      sparse.build(program);
    if (program.names.size() > 1 && program.names.size() <= offsets.size() / 2) {
      offsets.fill(UINT16_MAX);
      size_t pos = 0;
      for (int pc = program.entry; pc; pc = program.code[pc].b) {
        auto n = program.code[pc];
        if (n.op == Op::byte) ++pos;
        if (n.op == Op::save) {
          if (!valid_tag(n.a, program.names.size()))
            ::rexc::detail::invalid({0, "invalid fixed tag"});
          offsets[n.a] = uint16_t(pos);
        }
      }
    }
  }

  bool plan_edge(const Program& p) {
    EdgeScan candidate;
    candidate.build(p);
    if (!candidate.complete()) return false;
    edge = base::make_box<EdgeScan>(candidate);
    scan = ScanKind::edge;
    return true;
  }

  // These scans prove both endpoints. Their first hit is also the
  // longest possible match at that start, so no full DFA is needed.
  [[gnu::noinline]] bool plan_delimited(const Program& p,
                                        const Analysis& facts) {
    if (facts.head.op == Op::alt) return plan_edge(p);
    if (facts.head.op != Op::byte || facts.cyclic) return false;
    Suffix candidate(p);
    if (!candidate.length || candidate.head < 0) return false;
    suffix = base::make_box<Suffix>(candidate);
    select_suffix(p);
    return true;
  }

  bool complete_scan() const {
    return (edge && edge->complete()) || (suffix && suffix->head >= 0);
  }

  Capture anchored_scan(View text, bool full) const {
    if (suffix) {
      // Only the first bounded field can start at zero.
      auto bound = suffix->maximum + suffix->length + 2;
      if (full && text.size() > bound) return {};
      text = text.substr(0, bound);
    }
    auto hit = scan_simple(text, 0);
    if (!hit || hit->data() != text.data() ||
        (full && hit->size() != text.size()))
      return {};
    return hit;
  }

  // A complete word delimited by two boundaries identifies its winning
  // branch by length without determinizing the capture graph.
  [[gnu::noinline]] bool plan_boundary(const Program& p) {
    auto head = p.code[p.entry];
    // A complete word scan proves both endpoints directly. Recognize it
    // before building the split, width and capture analysis for other plans.
    if (p.code.size() > limit) return false;
    if (p.names.size() == 1) return plan_edge(p);
    if (!head.a && p.names.size() <= inline_slots) {
      WordChoices words;
      if (!words.collect(p, head.b)) return false;
      word_choices = base::make_box<WordChoices>(words);
      return true;
    }
    return false;
  }

  // An anchored chain answers every query at position zero. Build only
  // one verifier and skip subset construction for both implementations.
  [[gnu::noinline]] bool plan_anchored(const Program& p, bool native_enabled) {
    if (!p.min_bytes || p.names.size() <= 1 || p.names.size() > inline_slots ||
        p.code.size() > limit || p.code[p.entry].op != Op::begin)
      return false;
    AnchoredChain plan;
#ifdef REXC_DETAIL_NATIVE
    if (native_enabled) plan.native = Tagged::anchored(p, true);
#else
    (void)native_enabled;
#endif
    if (!plan.native && !plan.build(p)) return false;
    chain = base::make_box<AnchoredChain>(base::move(plan));
    anchored_width = p.min_bytes;
    auto head = p.code[p.code[p.entry].b];
    if (head.op == Op::byte) {
      Interval range(p.sets[head.a]);
      if (range.lo == range.hi) initial = range.lo;
    }
    return true;
  }

  void plan_native() {
#ifdef REXC_DETAIL_NATIVE
    // Capture extraction uses its own tagged or interpreted path.
    // Only test() needs the Boolean JIT for branching expressions.
    // Keep large capture verifiers eager to avoid allocating scratch
    // space on the first full match.
    if (!program.straight && !window &&
        (program.names.size() == 1 || Native::fits_stack(program)))
      pending_native.store(true, base::relaxed);
    else
#endif
      native.build(program, direct);
#ifdef REXC_DETAIL_NATIVE
    if (program.width <= 64 && program.names.size() == 1 && !program.straight &&
        !sequence.valid && sequence.candidate.byte < 0 &&
        !sequence.candidate.anchored && scan == ScanKind::general)
      // A back edge is necessary for a path to survive an unbounded
      // cycle. Keep acyclic programs on the branch-free cache walker.
      for (size_t i = 1; i < program.code.size(); ++i) {
        auto n = program.code[i];
        if (n.op == Op::alt && n.a >= int(i)) {
          hot = base::make_box<HotLoops>();
          break;
        }
      }
    // A bounded class run can have many optional exits and no literal
    // to start a tagged search. Without captures the compact sequence
    // and ordered count rows already handle these cases.
    if (sequence.valid && !sequence.boundary && !sequence.end_run.length &&
        !(sequence.grouped && sequence.candidate.byte < 0 &&
          program.names.size() == 1) &&
        !sequence.separated.right && scan == ScanKind::general) {
      auto t = base::make_box<Tagged>();
      if (t->build(program, true)) tagged = base::move(t);
    }
    if (program.straight && native.get() && program.names.size() <= inline_slots)
      verify_fixed = base::none_of(
          program.code.begin(), program.code.end(),
          [](Node n) { return n.op == Op::begin || n.op == Op::end; });
#endif
  }

  void plan_table(bool native_enabled) {
    run = ClassRun(program);
    if (run.head < 0 && run.tail >= 0 && program.straight &&
        program.names.size() == 1)
      scan = ScanKind::byte_class;
    if (program.straight)
      plan_straight();
    else
      plan_sequence();
    if (scan == ScanKind::general) {
      EdgeScan candidate;
      candidate.build(program);
      if (candidate.kind != EdgeScan::none) {
        edge = base::make_box<EdgeScan>(candidate);
        scan = ScanKind::edge;
      }
    }
    if (native_enabled) plan_native();
  }
};

}  // namespace rexc::detail

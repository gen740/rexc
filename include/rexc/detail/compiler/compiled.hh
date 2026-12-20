#pragma once
#include <atomic>
#include <cassert>
#include <memory>
#include <mutex>
#include <string>
#include <variant>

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
  // Select the existence kernel once, after all early compilation exits.
  enum class Probe : unsigned char {
    simple,
    direct,
    sparse_column,
    separator,
    branch,
    ordered,
    dictionary,
    literal,
    whole,
    chain,
    one_pass,
    lines,
    end_run,
    window,
    choice,
    general
  };
  Probe probe;
  enum class RangeStart : unsigned char {
    normal,
    fixed_boundary,
    suffix,
    short_pair,
    dictionary,
    short_literal,
    short_class,
    short_context,
    short_tail,
    leading_run,
    required,
    branch,
    fixed,
    compact,
    whole
  };
  RangeStart range_start;
  // Keep the two predicate IDs next to the dispatch tags.
  std::uint16_t leading_skip = 0, leading_need = 0;

  std::string group_names;
  Program program;
  mutable Native native;
#ifdef REXC_DETAIL_NATIVE
  mutable std::once_flag native_once;
  mutable std::atomic<bool> pending_native{false};
#endif

  // Full tests and status queries may request a deferred verifier.
  // Independent search plans never read it during publication.
  const Native& verifier() const {
#ifdef REXC_DETAIL_NATIVE
    if (pending_native.load(std::memory_order_acquire))
      std::call_once(native_once, [&] {
        if (auto& full = engine.full_program(program); &full != &program) {
          native.build(full, direct);
        } else if (compact || (window.length && program.straight)) {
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
        pending_native.store(false, std::memory_order_release);
      });
#endif
    return native;
  }

  // The anchored path has one predicate per byte. Omit save nodes
  // from the walk and reuse the class scanner's otherwise idle storage.
  bool linear_prefix(View s) const {
    if (s.size() < window.length) return false;
    for (size_t i = 0; i < window.length; ++i)
      if (!program.sets[classes[i]].has(static_cast<unsigned char>(s[i])))
        return false;
    return true;
  }

  size_t native_size() const {
#ifdef REXC_DETAIL_NATIVE
    if (pending_native.load(std::memory_order_acquire)) return 0;
#endif
    return native.size();
  }

  Direct direct;
  Filter filter;
  // Zero disables this guard. Only anchored plans with proven width
  // can reject a subject before the search machinery runs.
  size_t anchored_width = 0;
  int initial = -1;
  SearchEngine engine;
  Prefilter prefilter;
  // Full matches and simple scans do not need the interior guard.
  // Publish it once on the first general search across regex copies.
  mutable std::once_flag witness_ready;
  // Literal alternatives own the scan outright. Their search never
  // needs the general witness, so reuse the same inline storage.
  mutable std::variant<std::monostate, Alternatives, ByteWitness> filter_plan;
  bool use_witness = false;
  bool early_prefix = false, word_prefix = false;
  bool guard_heads = false;
  int short_guard = -1;

  const Alternatives& alternatives() const {
    assert(scan == ScanKind::choices);
    return std::get<Alternatives>(filter_plan);
  }

  const ByteWitness& witness_plan() const {
    assert(scan != ScanKind::choices);
    std::call_once(witness_ready,
                   [&] { filter_plan.emplace<ByteWitness>().build(program); });
    return std::get<ByteWitness>(filter_plan);
  }

  size_t candidate(View text, bool existence) const {
    if (!use_witness) return 0;
    if (text.size() < 256) {
      if (!guard_heads) return 0;
      if (existence && prefilter.required.byte >= 0 &&
          prefilter.required.byte < 128 && prefilter.required.other < 0 &&
          text.find(char(prefilter.required.byte)) == View::npos)
        return View::npos;
      if (short_guard >= 0 && text.find(char(short_guard)) == View::npos)
        return View::npos;
      auto start = guard(text, 0);
      if (!existence || start == View::npos) return start;
      const auto& plan = std::get<ByteWitness>(filter_plan);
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
  mutable std::once_flag counter_ready;
  mutable std::unique_ptr<CountDfa> counter;

  template <CountDfa::Query query>
  std::optional<size_t> count_rows(View text, size_t pos) const {
    if (program.code.empty() || pos > text.size() || text.size() - pos < 256)
      return {};
    const auto& plan = witness_plan();
    if (!large)
      std::call_once(counter_ready,
                     [&] { counter = std::make_unique<CountDfa>(); });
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
    return rows.count<query>(
        program, text, [&](int id, int c) { return program.sets[id].has(c); },
        pos, seek, plan.sparse(program));
  }

  std::unique_ptr<OnePass> one_pass;
  std::unique_ptr<FixedPair> fixed_pair;

  struct AnchoredChain : CaptureChain {
    std::unique_ptr<Tagged> native;

    // Tags belong to the invocation, so concurrent calls share only code.
    bool match(View s, size_t count, Capture* out, bool full = false) const {
      if (!native) return CaptureChain::match(s, count, out);
      size_t tags[inline_tags];
      if (!native->k(s, native->tables, tags) || (full && tags[1] != s.size()))
        return false;
      for (size_t i = 0; i < count; ++i)
        out[i] = s.substr(tags[2 * i], tags[2 * i + 1] - tags[2 * i]);
      return true;
    }
  };

  std::unique_ptr<AnchoredChain> chain;
  std::unique_ptr<WordChoices> word_choices;
  SparseColumn sparse;

  Bidirectional* scanner() const { return engine.scanner(program); }

  std::optional<SpanPlan::Recipe> universal;

  bool rejects(View text, size_t start) const {
    return text.size() > maximum_width ||
           (anchored_width && (start || text.size() < anchored_width ||
                               (initial >= 0 && text.front() != char(initial))));
  }

  ScanKind scan = ScanKind::general;
  bool compact = false;
  unsigned char ending_literals = 0;

  void match_end(View text, bool search, size_t start, Capture* out) const {
    sequence.end_run.match(program, text, search, start, out,
                           View(literal.bytes, ending_literals));
  }

  size_t empty_after = 0;
  OptionalRun optional_run;
  DirectLiteral literal;
  unsigned char classes[256]{};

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
             limit = start + std::min(run_max, s.size() - start);
      while (end < limit && classes[static_cast<unsigned char>(s[end])]) ++end;
      if (end - start >= minimum && (mode != Mode::full || end == s.size()))
        return s.substr(start, end - start);
      if (mode != Mode::search || end == s.size()) break;
      start = end + 1;
    }
    return {};
  }

  Capture scan_simple(View s, size_t start) const {
    LiteralCursor cursor;
    return scan_simple<false>(s, start, cursor);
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
        assert(false && "general plan needs a verifier");
        return {};
      case ScanKind::context:
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
        return literal.context(s, start, cursor, classes);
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
      case ScanKind::folded_triple: {
        auto at = scan == ScanKind::folded_triple
                      ? cursor.next<true>(s, start, literal.bytes)
                      : cursor.next(s, start, literal.bytes);
        if (at == View::npos) return {};
        return s.substr(at, 3);
      }
      case ScanKind::plain:
        return literal_search(s, start);
      case ScanKind::counted:
        return counted(s, Mode::search, start);
      case ScanKind::run: {
#ifdef REXC_DETAIL_AVX2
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
          return fixed_pair->search(program, classes, s.substr(start));
        return engine.get<KeyChoices>()->search(program, s, start);
      case ScanKind::choices: {
        auto hit = alternatives().search(s, start);
        if (hit.empty()) return {};
        return hit;
      }
      case ScanKind::ending:
        if (suffix.length != 3) {
          auto hit = suffix.search(program, s, start, &cursor);
          return hit.empty() ? Capture{} : Capture(hit);
        }
        return suffix.ending(program, s, start, cursor, classes);
      case ScanKind::fixed_tail: {
        // The singleton fixes the start. Bits 0 and 1 describe the
        // first predicate and the intervening repeated class.
        if (s.size() - start < program.length) return {};
        // When the tail cannot occur in the interior, no overlapping
        // candidate can end before this byte becomes the next head.
        const size_t step = classes[filter.byte] & 2 ? 1 : filter.offset;
        for (size_t i = start + filter.offset; i < s.size(); i += step) {
          i = next_tail(s, i, char(filter.byte), step);
          if (i == View::npos) break;
          const auto first = i - filter.offset;
          if (filter.offset > 1 &&
              !(classes[static_cast<unsigned char>(s[i - 1])] & 2))
            continue;
          if (!(classes[static_cast<unsigned char>(s[first])] & 1)) continue;
          auto j = first + 1;
          if (i - j >= 32) {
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
      case ScanKind::masked:
        return engine.get<FixedMask>()->search(s, start);
      case ScanKind::edge:
        if (edge.kind == EdgeScan::separated) {
          // A [^B]* B | B. A closing delimiter is a complete match on
          // its own. An opening delimiter consumes through the next B.
          auto pos = cursor.delimiter<true>(s, start, edge.head, edge.tail);
          if (pos == View::npos) return {};
          if (s[pos] == char(edge.tail)) return s.substr(pos, 1);
          auto end = s.find(char(edge.tail), pos + 1);
          if (end == View::npos) return {};
          return s.substr(pos, end + 1 - pos);
        }
        if constexpr (Resume) {
          if (edge.kind == EdgeScan::fallback_run)
            return edge.greedy(program, s, start, cursor.resume);
        }
        if (edge.kind == EdgeScan::records)
          return edge.record_search(program, s, start, classes);
        return edge.search(program, s, start);
      case ScanKind::fields: {
        auto hit = delimited.search(program, s, start, classes);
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
  Window window;
  Delimited delimited;
  Sequence sequence;
  Separator separator;
  Suffix suffix;
  EdgeScan edge;
  std::array<size_t, inline_tags> offsets{};

  std::unique_ptr<LargePlan> large;
  std::unique_ptr<Tagged> tagged;
  std::unique_ptr<HotLoops> hot;
  bool verify_fixed = false;
  std::unique_ptr<const SpanPlan> spans;
  std::unique_ptr<const SpanPlan::Cycle> literal_cycle;
  DeferredRows<ByteRows> capture_rows;

  bool untagged_count() const {
    if (probe != Probe::general || !program.min_bytes || program.straight ||
        program.code.empty() || program.code.size() > limit)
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
        (probe == Probe::branch || probe == Probe::choice || prefilter.prefix))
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

  std::optional<bool> row_probe(View s, size_t start) const {
    Capture out[inline_slots];
    if (row_match(s, Mode::search, start, out)) return bool(out[0]);
    return {};
  }

  [[gnu::noinline]] void simulate(View s, Mode mode, size_t start, Capture* out,
                                  std::vector<size_t>* reuse) const {
    auto candidate = sequence.candidate;
    if (mode == Mode::search && start < s.size() && s.size() - start >= 512 &&
        !candidate.anchored && candidate.byte < 0 && program.names.size() == 1) {
      LazySearch::Resume resume;
      if (hot ? LazySearch::search(program, s, start, out, hot.get(), &resume)
              : LazySearch::search<std::nullptr_t>(program, s, start, out,
                                                   nullptr, &resume))
        return;
      return simulate_threads(s, mode, start, out, reuse, &resume);
    }
    simulate_threads(s, mode, start, out, reuse, nullptr);
  }

  void simulate_threads(View s, Mode mode, size_t start, Capture* out,
                        std::vector<size_t>* reuse,
                        const LazySearch::Resume* resume) const {
    size_t words = bank_words(program.code.size(), program.names.size());
    size_t small[512];
    std::vector<size_t> local;
    auto scratch = small;
    if (words > std::size(small)) {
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
      if (tagged->k(s.substr(start), tagged->tables, tags)) {
        if (mode == Mode::full && tags[1] != s.size()) return true;
        for (size_t i = 0; i < (Groups ? program.names.size() : 1); ++i)
          out[i] = s.substr(start + tags[2 * i], tags[2 * i + 1] - tags[2 * i]);
        return true;
      }
      if (mode != Mode::search || start == s.size()) return true;
      ++start;
      // All other starts inside this first run reach the same delimiter.
      int first = sequence.candidate.first;
      if (first >= 0 && sequence.candidate.byte >= 0)
        while (start < s.size() &&
               program.sets[first].has(static_cast<unsigned char>(s[start])))
          ++start;
      if (tags[1] > budget) return false;
      budget -= tags[1];
    }
    return true;
  }

  // Only names survive compilation. Short names fit in the string's
  // inline storage even when the source pattern is much longer.
  void save_names(View s) {
    for (size_t i = 1; i < program.names.size(); ++i) {
      auto& name = program.names[i];
      if (!name.length) continue;
      auto offset = group_names.size();
      group_names.append(s.substr(name.offset, name.length));
      name.offset = offset;
    }
  }

  // A literal list that fits in the compact prefix filter needs no
  // intermediate graph. Keep pairs on the fixed-width batch path.
  bool literal_list(View s) {
    if (s.size() < 5 || s.size() > limit || s.find('|') == View::npos)
      return false;
    auto separators = std::count(s.begin(), s.end(), '|');
    if (separators < 2 || size_t(separators) >= Alternatives::buckets)
      return false;
    auto& plan = filter_plan.emplace<Alternatives>();
    size_t minimum = View::npos;
    if (!Dictionary::literals(s, [&](View part) {
          size_t first = plan.used;
          std::copy(part.begin(), part.end(), plan.bytes + first);
          plan.used += part.size();
          minimum = std::min(minimum, part.size());
          return plan.append(first, false);
        }))
      return false;
    plan.prepare();
    scan = ScanKind::choices;
    program.min_bytes = minimum;
    return true;
  }

  explicit Compiled(View s, bool native_enabled) {
    compile(s, native_enabled);
    if (edge.kind == EdgeScan::records && scan == ScanKind::edge)
      edge.classify(program, classes);
    probe = select_probe();
    // Ordered capture searches already seek the common literal before
    // verifying a candidate. A second, weaker byte filter can scan the
    // entire gap to the first match before the prefix scan even starts.
    const bool seeks_prefix = prefilter.prefix && program.names.size() > 1;
    use_witness = ((probe == Probe::general &&
                    (engine.empty() || engine.get<Keywords>())) ||
                   (probe == Probe::ordered && !seeks_prefix)) &&
                  !program.straight && program.min_bytes &&
                  !program.code.empty() && program.code.size() <= limit;
    if (use_witness) {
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
      guard_heads = head.op == Op::boundary || head.op == Op::save ||
                    head.op == Op::alt ||
                    (head.op == Op::byte && program.code[head.b].op == Op::byte);
    }
    range_start = select_range_start();
  }

  RangeStart select_range_start() {
    if (direct.active && (direct.begin || direct.end) && !direct.run &&
        direct.length && program.names.size() == 1)
      return RangeStart::fixed;
    if (scan == ScanKind::edge &&
        (edge.kind == EdgeScan::fixed || edge.kind == EdgeScan::anchored))
      return RangeStart::suffix;
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (scan == ScanKind::context) return RangeStart::short_context;
#endif
    if (whole_search) return RangeStart::whole;
    if (compact && scan == ScanKind::general) return RangeStart::compact;
    if (program.names.size() == 1 && probe == Probe::simple) {
      if (scan == ScanKind::byte_class) return RangeStart::short_class;
      if (scan == ScanKind::fixed_tail && filter.offset == 1)
        return RangeStart::short_tail;
      if (scan == ScanKind::plain && direct.length)
        return RangeStart::short_literal;
    }
    if (chain && chain->boundary && chain->optional == View::npos &&
        std::none_of(chain->fields.begin(), chain->fields.end(),
                     [](const auto& field) { return field.loop; })) {
      size_t width = 0;
      for (const auto& field : chain->fields) width += field.minimum;
      if (width && width == program.min_bytes) return RangeStart::fixed_boundary;
    }
    if (probe == Probe::dictionary) return RangeStart::dictionary;
    if (fixed_pair && fixed_pair->length == 1 && scan == ScanKind::general)
      return RangeStart::short_pair;
    if (probe == Probe::branch) return RangeStart::branch;
    if (use_witness || chain) {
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
              leading_skip = body.a;
              leading_need = next.a;
              return RangeStart::leading_run;
            }
          }
        }
      }
    }
    if (probe == Probe::ordered && prefilter.required.byte >= 0)
      return RangeStart::required;
    return RangeStart::normal;
  }

  Probe select_probe() const {
    if (separator.byte >= 0) return Probe::separator;
    if (scan != ScanKind::general) return Probe::simple;
    // A native verifier checks a single window. Prefer the selective
    // column for contains() and keep count() on the same sparse iterator.
    if (sparse.ascii >= 0) return Probe::sparse_column;
    if (direct.active || verify_fixed) return Probe::direct;
    if (large && large->dictionary) return Probe::dictionary;
    if (large && !large->failure.empty()) return Probe::literal;
    if (sequence.end_run.length) return Probe::end_run;
    if (window.length) return Probe::window;
    if (lines.set >= 0) return Probe::lines;
    if (chain) return Probe::chain;
    if (one_pass && one_pass->anchored) return Probe::one_pass;
    if (whole_search && !large) return Probe::whole;
    if (engine.get<ChoiceWindow>()) return Probe::choice;
    if (engine.get<BranchFilter>()) return Probe::branch;
    if (engine.get<OrderedScan>()) return Probe::ordered;
    return Probe::general;
  }

  bool try_direct(View s) {
    Compiler cursor{s, true};
    if (!direct.parse(cursor, filter, offsets)) {
      filter = {};
      return false;
    }
    program.names = cursor.p.names;
    program.length = direct.length;
    if (direct.begin && direct.length) {
      anchored_width = direct.length;
      if (!filter.offset) initial = filter.byte;
    }
    scan = literal.prepare(direct, filter, program.names.size());
    save_names(s);
    return true;
  }

  void compile(View s, bool native_enabled) {
    // A raw literal needs no graph expansion. Keep one search plan even
    // when its byte length exceeds the instruction budget.
    if (s.size() >= limit &&
        s.find_first_of(R"(\.[]()|^$*+?{})") == View::npos) {
      large = std::make_unique<LargePlan>(s);
      program.length = s.size();
      if (native_enabled) native.build(program, direct);
      return;
    }
    if (s.size() >= 64) {
      if (auto words = Dictionary::parse(s)) {
        large = std::make_unique<LargePlan>(std::move(words));
        return;
      }
    }
    if (literal_list(s)) return;
    // An unescaped trailing word boundary needs context. Avoid a
    // speculative parse, leaving ambiguous backslashes to the parser.
    const bool boundary =
        s.ends_with(R"(\b)") && (s.size() == 2 || s[s.size() - 3] != '\\');
    if (!boundary && try_direct(s)) {
#ifdef REXC_DETAIL_NATIVE
      // Literal and class scanners already know the exact span. Only a
      // full test or an explicit JIT query needs executable memory.
      if (scan != ScanKind::general || direct.run || !direct.length)
        pending_native.store(native_enabled, std::memory_order_relaxed);
      else if (native_enabled)
        native.build(program, direct);
#endif
      return;
    }
    Compiler parser{s, true};
    std::optional<Compiler::SetCache> sets;
    // A long literal run can contribute one predicate per source byte.
    // Switch to hashing before linear deduplication dominates lowering.
    if (s.size() >= 24) parser.cache = &sets.emplace();
    parser.parse_tree();
    if (auto repeat = parser.counted_repeat(1)) {
      program = std::move(parser.p);
      program.min_bytes = repeat->minimum;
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
    empty_after = parser.empty_after;
    if (empty_after) {
      optional_run = OptionalRun(parser.p);
      if (optional_run.set >= 0) {
        program = std::move(parser.p);
        scan = ScanKind::optional_run;
        return;
      }
    }
    // A nonempty greedy class run has one maximal span at every start.
    // ClassRun retains the SIMD verifier without building a DFA.
    if (parser.p.run_set >= 0 && parser.p.minimum) {
      program = std::move(parser.p);
      run = ClassRun(program);
      scan = ScanKind::run;
      if (native_enabled) plan_native();
      return;
    }
    // Short straight predicates with a selective literal already have
    // a bounded direct verifier. A DFA duplicates the same byte checks.
    if (parser.p.straight && parser.p.names.size() == 1 &&
        parser.p.length >= 3 && parser.p.length <= 8 &&
        parser.p.code.size() == parser.p.length + 1) {
      auto f = fixed_filter(parser.p);
      if (f.gap && !f.fold) {
        program = std::move(parser.p);
        filter = f;
        for (int pc = program.entry; pc; pc = program.code[pc].b)
          if (program.code[pc].op != Op::byte)
            throw Error{0, "invalid straight predicate"};
        compact = true;
        return;
      }
    }
    // Untagged straight predicates prove both bounds. The JIT checks
    // the same sets as the portable verifier, without a transition table.
    if (parser.p.straight && parser.p.names.size() == 1 && parser.p.length &&
        parser.p.length <= 127 && parser.p.code.size() == parser.p.length + 1) {
      program = std::move(parser.p);
      compact = true;
      plan_table(false);
      if (native_enabled) {
#ifdef REXC_DETAIL_NATIVE
        if (scan == ScanKind::byte_class || scan == ScanKind::fixed_tail ||
            sparse.ascii >= 0)
          pending_native.store(true, std::memory_order_relaxed);
        else
#endif
        {
          native.build_predicates(program);
          verify_fixed = native.get() != nullptr;
        }
      }
      return;
    }
    // A fixed suffix at the absolute end has a single candidate. The
    // edge scanner can also recover a preceding greedy class run.
    if (parser.has_anchor && !parser.line_anchors &&
        parser.p.names.size() == 1 &&
        (parser.p.straight || parser.p.code[parser.p.entry].op == Op::alt)) {
      EdgeScan candidate;
      candidate.build(parser.p);
      if (candidate.kind == EdgeScan::fixed ||
          candidate.kind == EdgeScan::anchored) {
        program = std::move(parser.p);
        edge = candidate;
        scan = ScanKind::edge;
#ifdef REXC_DETAIL_NATIVE
        pending_native.store(native_enabled, std::memory_order_relaxed);
#endif
        return;
      }
    }
    if (parser.has_anchor && !parser.line_anchors && parser.p.straight &&
        parser.p.names.size() > 1 && parser.p.length <= 127 &&
        parser.p.sets.size() <= 256 &&
        parser.p.code[parser.p.entry].op == Op::begin) {
      Window fixed(parser.p, true);
      if (fixed.length) {
        program = std::move(parser.p);
        window = fixed;
        int offset = 0;
        for (int pc = program.entry; pc; pc = program.code[pc].b) {
          auto n = program.code[pc];
          if (n.op == Op::byte)
            classes[offset++] = static_cast<unsigned char>(n.a);
        }
        anchored_width = window.length;
        if (!window.filter.offset) initial = window.filter.byte;
#ifdef REXC_DETAIL_NATIVE
        pending_native.store(native_enabled, std::memory_order_relaxed);
#endif
        save_names(s);
        return;
      }
    }
    if (parser.has_anchor && !parser.line_anchors && !parser.p.straight) {
      auto& ending = sequence.end_run;
      ending.build(parser.p);
      if (ending.length) {
        program = std::move(parser.p);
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
        save_names(s);
        return;
      }
    }
    if (parser.has_boundary && parser.p.min_bytes && plan_boundary(parser.p)) {
      program = std::move(parser.p);
#ifdef REXC_DETAIL_NATIVE
      pending_native.store(native_enabled, std::memory_order_relaxed);
#endif
      save_names(s);
      return;
    }
#ifdef REXC_DETAIL_NATIVE
    if (native_enabled && plan_anchored(parser.p)) {
      program = std::move(parser.p);
      save_names(s);
      return;
    }
#endif
    // Wide anchored captures cannot use the inline chain. If lookahead
    // proves every choice, the one-pass machine is a complete verifier.
    // Avoid building a second, untagged automaton for the same language.
    if (parser.p.names.size() > inline_slots && parser.has_anchor &&
        !parser.p.straight) {
      OnePass plan;
      if (plan.build(parser.p, true, native_enabled) && !plan.speculative) {
        one_pass = std::make_unique<OnePass>(std::move(plan));
        program = std::move(parser.p);
        save_names(s);
#ifdef REXC_DETAIL_NATIVE
        pending_native.store(native_enabled, std::memory_order_relaxed);
#endif
        return;
      }
    }
    if (plan_choices(parser.p)) {
      program = std::move(parser.p);
      if (program.names.size() > 1) save_names(s);
      return;
    }
    // Short pairs and complete captured branches already have ordered
    // search verifiers. Only a full test needs their subset table.
    if ((fixed_pair && fixed_pair->length == 1) ||
        (parser.p.names.size() > 1 && !parser.has_anchor &&
         !parser.has_boundary && plan_branches(parser.p, parser.p.entry))) {
      program = std::move(parser.p);
      if (program.names.size() > 1) save_names(s);
#ifdef REXC_DETAIL_NATIVE
      pending_native.store(native_enabled, std::memory_order_relaxed);
#endif
      return;
    }
    const Analysis facts(parser.p);
    const Planner planner{facts};
    if (!facts.captured && !parser.line_anchors && facts.compact &&
        parser.p.min_bytes && facts.splits &&
        (!parser.has_anchor || facts.head.op == Op::alt) &&
        plan_delimited(parser.p, facts)) {
      program = std::move(parser.p);
      if (native_enabled) plan_native();
      return;
    }
    static_cast<Bounds&>(*this) = facts.bounds;
    prefilter.first = facts.first;
    prefilter.second = facts.second;
    bool chunks = parser.p.names.size() == 1 && edge.chunks(parser);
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
        program = std::move(parser.p);
        sequence = plan;
        save_names(s);
        plan_table(native_enabled);
        return;
      }
    }
    if (!chunks && !parser.has_anchor && !parser.has_boundary &&
        engine.empty() && planner.prefer_lazy_pair(graph)) {
      program = std::move(parser.p);
      engine.defer(/*full=*/true);
#ifdef REXC_DETAIL_NATIVE
      pending_native.store(native_enabled, std::memory_order_relaxed);
#endif
      return;
    }
    if (engine.empty() && planner.prefer_ordered(parser.has_boundary))
      planner.ordered(engine, graph, [&](int id) { return graph.sets[id]; });
    // A captured run before a word assertion may be empty. Once the
    // mandatory word has been found, keep the registers of the ordered
    // walker instead of materializing the full Thompson frontier.
    if (engine.empty() && facts.compact && facts.captured &&
        parser.has_boundary && graph.min_bytes &&
        Delimited::star(graph, facts.entry) >= 0)
      planner.ordered(engine, graph, [&](int id) { return graph.sets[id]; });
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
      program = std::move(parser.p);
      save_names(s);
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
        program = std::move(parser.p);
        plan_table(true);
        return;
      }
      parser.p.width = 0;
    }
#endif
    // finish() appends DFA rows and columns, preserving the lowered
    // instruction and predicate indices used by the verifier.
    program = (planner.prefer_tagged(graph) || engine.get<OrderedScan>())
                  ? std::move(parser.p)
                  : parser.finish();
    if (chunks && scan == ScanKind::general) scan = ScanKind::edge;
    save_names(s);
    plan_search(planner, parser.has_boundary, parser.has_anchor, chunks,
                native_enabled);
    if (program.rows.empty()) {
      large = std::make_unique<LargePlan>(program, engine.needs_entry());
      if (native_enabled) native.build(program, direct);
      return;
    }
    plan_table(native_enabled);
  }

  // Prefer a batch scanner for plain literals and fixed pairs. Keyed
  // branches already verify every prefix, gap and tail in priority order,
  // so they need no second automaton for full and prefix matches.
  bool plan_choices(const Program& p) {
    if (p.names.size() == 2 && p.code[p.entry].op != Op::save) {
      ChoiceWindow w;
      if (!w.build(p)) return false;
      engine.set(std::make_unique<ChoiceWindow>(std::move(w)));
      return true;
    }
    if (p.names.size() != 1 || p.code[p.entry].op != Op::alt) return false;
    KeyChoices plan;
    const bool keyed = plan.collect(p, p.entry) && plan.within_budget();
    const bool complete = keyed && plan.standalone();
    if (!complete) {
      if (p.code.size() > limit) return false;
      FixedPair pair;
      if (pair.build(p, classes)) fixed_pair = std::make_unique<FixedPair>(pair);
      if (filter_plan.emplace<Alternatives>(p).count) {
        scan = ScanKind::choices;
        return true;
      }
    }
    if (!keyed) return false;
    plan.refine(p);
    scan = ScanKind::keyed;
    engine.set(std::make_unique<KeyChoices>(plan));
    return true;
  }

  bool plan_branches(const Program& p, int entry) {
    BranchFilter plan;
    if (!plan.build(p, entry)) return false;
    if (p.min_bytes > 16) plan.prepare_run(p);
    engine.set(std::make_unique<BranchFilter>(plan));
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
      if (cycle) literal_cycle = std::make_unique<SpanPlan::Cycle>(*cycle);
    }
    if (!program.straight && program.names.size() > 1 &&
        program.code[program.entry].op == Op::begin) {
      OnePass plan;
      if (plan.build(program, true, native_enabled))
        one_pass = std::make_unique<OnePass>(std::move(plan));
    }
    if ((!one_pass || !one_pass->native) && program.names.size() > 1 &&
        program.names.size() <= inline_slots) {
      auto first = program.code[program.entry];
      if (first.op == Op::begin) {
        AnchoredChain plan;
        if (plan.build(program))
          chain = std::make_unique<AnchoredChain>(std::move(plan));
      }
    }
    planner.select(
        engine, program, boundary, [&](int id) { return program.sets[id]; },
        [&]() -> const auto& { return program.sets; }, false);
    universal = SpanPlan::universal(program);
    if (engine.empty() && (facts.captured || scan != ScanKind::choices))
      plan_branches(program, facts.entry);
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
    if (order == Planner::Ordered::first)
      planner.ordered(engine, program, [&](int id) { return program.sets[id]; });
    if (!chunks && program.min_bytes && !program.straight && engine.empty() &&
        !prefilter.prefix && !universal &&
        (prefix_pair || planner.bidirectional(program))) {
      if (!facts.captured && !boundary && !anchor) {
        engine.defer();
      } else if (auto plan = std::make_unique<Bidirectional>();
                 plan->build(program)) {
        engine.set(std::move(plan));
        OnePass extract;
        if (extract.build(program, false))
          one_pass = std::make_unique<OnePass>(std::move(extract));
      }
    }
    if (engine.empty() && order == Planner::Ordered::fallback)
      planner.ordered(engine, program, [&](int id) { return program.sets[id]; });
  }

  void select_class(ScanKind kind, const Bits& set) {
    set.expand(classes);
    scan = kind;
  }

  void plan_sequence() {
    if (!sequence.valid) sequence = Sequence(program);
    separator.build(program);
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (literal.build_context(program, sequence, classes))
      scan = ScanKind::context;
#endif
    if (sequence.valid) return;

    suffix = Suffix(program);
    if (suffix.length) {
      if (suffix.length == 3)
        select_class(ScanKind::ending, program.sets[suffix.body]);
      return;
    }
    window = Window(program);
    if (window.anchored && window.length) {
      anchored_width = window.length;
      if (!window.filter.offset) initial = window.filter.byte;
    }
    if (!window.length && program.names.size() > 1) {
      SpanPlan plan(program);
      if (plan.kind != SpanPlan::fallback)
        spans = std::make_unique<SpanPlan>(plan);
    }
    delimited = Delimited(program);
    if (delimited.length && delimited.rest >= 0)
      select_class(ScanKind::fields, program.sets[delimited.rest]);
  }

  void plan_straight() {
    sparse.build(program);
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
      auto plan = std::make_unique<FixedMask>();
      if (plan->build(program, [&](int id) { return program.sets[id]; }, 256)) {
        engine.set(std::move(plan));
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
        for (int i = 0; i < 256; ++i)
          classes[i] =
              program.sets[first.a].has(i) | (program.sets[middle].has(i) << 1);
        scan = ScanKind::fixed_tail;
      }
    }
    if (program.names.size() <= offsets.size() / 2) {
      offsets.fill(View::npos);
      size_t pos = 0;
      for (int pc = program.entry; pc; pc = program.code[pc].b) {
        auto n = program.code[pc];
        if (n.op == Op::byte) ++pos;
        if (n.op == Op::save) {
          if (!valid_tag(n.a, program.names.size()))
            throw Error{0, "invalid fixed tag"};
          offsets[n.a] = pos;
        }
      }
    }
  }

  bool plan_edge(const Program& p) {
    EdgeScan candidate;
    candidate.build(p);
    if (!candidate.complete()) return false;
    edge = candidate;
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
    suffix = candidate;
    scan = ScanKind::ending;
    if (suffix.length == 3) select_class(scan, p.sets[suffix.body]);
    return true;
  }

  bool complete_scan() const {
    return edge.complete() || (suffix.length && suffix.head >= 0);
  }

  Capture anchored_scan(View text, bool full) const {
    if (suffix.length) {
      // Only the first bounded field can start at zero.
      auto bound = suffix.maximum + suffix.length + 2;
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
  // branch by length. An anchored chain can test the boundary at a fixed
  // offset. Neither search needs to determinize the capture graph.
  [[gnu::noinline]] bool plan_boundary(const Program& p) {
    auto head = p.code[p.entry];
    // A complete word scan proves both endpoints directly. Recognize it
    // before building the split, width and capture analysis for other plans.
    if (head.op == Op::boundary && p.names.size() == 1 && p.code.size() <= limit)
      return plan_edge(p);
    if (head.op == Op::boundary && !head.a && p.names.size() > 1 &&
        p.names.size() <= inline_slots && p.code.size() <= limit) {
      WordChoices words;
      if (!words.collect(p, head.b)) return false;
      word_choices = std::make_unique<WordChoices>(words);
      return true;
    }
    if (head.op != Op::begin) return false;
    AnchoredChain plan;
    if (!plan.build(p) || !plan.boundary || plan.optional != View::npos ||
        std::any_of(plan.fields.begin(), plan.fields.end(),
                    [](const auto& f) { return f.loop; }))
      return false;
    chain = std::make_unique<AnchoredChain>(std::move(plan));
    return true;
  }

#ifdef REXC_DETAIL_NATIVE
  // The tagged kernel handles both prefix and full matches, so we
  // can omit the fallback DFA and field tables when it succeeds.
  [[gnu::noinline]] bool plan_anchored(const Program& p) {
    if (!p.min_bytes || p.names.size() <= 1 || p.names.size() > inline_slots ||
        p.code.size() > limit || p.code[p.entry].op != Op::begin)
      return false;
    auto kernel = Tagged::anchored(p, true);
    if (!kernel) return false;
    chain = std::make_unique<AnchoredChain>();
    chain->native = std::move(kernel);
    anchored_width = p.min_bytes;
    auto head = p.code[p.code[p.entry].b];
    if (head.op == Op::byte) {
      Interval range(p.sets[head.a]);
      if (range.lo == range.hi) initial = range.lo;
    }
    return true;
  }
#endif

  void plan_native() {
#ifdef REXC_DETAIL_NATIVE
    // Capture extraction uses its own tagged or interpreted path.
    // Only test() needs the Boolean JIT for branching expressions.
    // Keep large capture verifiers eager to avoid allocating scratch
    // space on the first full match.
    if (!program.straight && !window.length &&
        (program.names.size() == 1 || Native::fits_stack(program)))
      pending_native.store(true, std::memory_order_relaxed);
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
          hot = std::make_unique<HotLoops>();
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
      auto t = std::make_unique<Tagged>();
      if (t->build(program, true)) tagged = std::move(t);
    }
    if (program.straight && native.get() && program.names.size() <= inline_slots)
      verify_fixed = std::none_of(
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
      edge.build(program);
      if (edge.kind != EdgeScan::none) scan = ScanKind::edge;
    }
    if (native_enabled) plan_native();
  }
};

}  // namespace rexc::detail

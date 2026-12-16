#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "../engine/capture_chain.hh"
#include "../engine/large.hh"
#include "../engine/one_pass.hh"
#include "../engine/run.hh"
#include "../engine/span.hh"
#include "../jit/hot.hh"
#include "../jit/jit.hh"
#include "../jit/tagged.hh"
#include "../scan/edge_scan.hh"
#include "../scan/fixed_pair.hh"
#include "../scan/scan_alternatives.hh"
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
    general
  };
  Probe probe;
  enum class RangeStart : unsigned char {
    normal,
    fixed_boundary,
    short_pair,
    dictionary,
    short_literal,
    short_class,
    required,
    branch,
    fixed,
    compact,
    whole
  };
  RangeStart range_start;

  std::string group_names;
  Program program;
  mutable Native native;
#ifdef REXC_DETAIL_NATIVE
  mutable std::once_flag native_once;
  mutable std::atomic<bool> pending_native{false};
#endif

  // Only full tests need the general Boolean verifier. Search windows
  // and straight-line plans use eager code and never race its publication.
  const Native& verifier() const {
#ifdef REXC_DETAIL_NATIVE
    if (pending_native.load(std::memory_order_acquire))
      std::call_once(native_once, [&] {
        native.build(program, direct);
        pending_native.store(false, std::memory_order_release);
      });
#endif
    return native;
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
#ifdef REXC_DETAIL_AVX2
  int prefix_band = -1;

  // If the first 25 bytes share their high three bits, every match
  // starting in [i,i+55] must intersect [i+24,i+55] in that band.
  // Stop at the first possible block and let the usual filter verify it.
  static size_t skip_bands(View s, size_t i, size_t last, int band) {
    auto mask = _mm256_set1_epi8(char(0xe0)),
         want = _mm256_set1_epi8(char(band));
    for (; last - i >= 224; i += 224) {
      auto eq = [&](size_t offset) {
        auto v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(s.data() + i + 24 + offset));
        return _mm256_cmpeq_epi8(_mm256_and_si256(v, mask), want);
      };
      auto block = _mm256_or_si256(_mm256_or_si256(eq(0), eq(56)),
                                   _mm256_or_si256(eq(112), eq(168)));
      if (_mm256_movemask_epi8(block)) break;
    }
    return i;
  }
#endif
  SearchEngine engine;
  Prefilter prefilter;
  std::unique_ptr<OnePass> one_pass;
  std::unique_ptr<FixedPair> fixed_pair;
  std::unique_ptr<CaptureChain> chain;
  std::unique_ptr<WordChoices> word_choices;
  SparseColumn sparse;

  Bidirectional* scanner() const { return engine.scanner(program); }

  std::optional<SpanPlan::Recipe> universal;

  bool rejects(View text, size_t start) const {
    return text.size() > maximum_width ||
           (anchored_width && (start || text.size() < anchored_width ||
                               (initial >= 0 && text.front() != char(initial))));
  }

  // Non-empty capture-free plans can advance an iterator by replacing
  // only its whole-match span.
  struct Scan {
    enum class Literal { plain, pair, triple, frequent_triple, folded_triple };
    enum class Class { byte_class, counted, run };
    enum class Multi { choices, keyed };
    enum class Anchored { ending, context, fixed_tail };
    enum class Direct { masked, fields, edge };

    std::variant<std::monostate, Literal, Class, Multi, Anchored, Direct> kernel;

    bool general() const { return kernel.index() == 0; }

    template <class T>
    bool is(T value) const {
      auto k = std::get_if<T>(&kernel);
      return k && *k == value;
    }

    bool paired() const { return is(Literal::pair) || is(Anchored::context); }

    bool triple() const {
      auto k = std::get_if<Literal>(&kernel);
      return k && *k != Literal::plain && *k != Literal::pair;
    }
  } scan;

  bool periodic = false, compact = false;
  size_t empty_after = 0;
  char literal[64]{};
  unsigned char classes[256]{};

#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
  // X+ Y+ literal optionally followed by Y+ X+. Each boundary is
  // determined by disjoint classes. A rejected suffix cannot hide a
  // later match, so resume at the next literal, including overlaps.
  size_t word_size = 0;
  bool trailing = false;

  void build_context() {
    auto c = sequence.candidate;
    if (!sequence.valid || program.names.size() != 1 || c.second < 0 ||
        c.byte < 0)
      return;
    int second = Candidate::plus(program, program.entry);
    int pc = Candidate::plus(program, second);
    size_t n = 0;
    while (pc && Candidate::plus(program, pc) < 0) {
      auto inst = program.code[pc];
      if (inst.op != Op::byte || n >= sizeof(literal)) return;
      Interval r(program.sets[inst.a]);
      if (r.lo != r.hi) return;
      literal[n++] = char(r.lo);
      pc = inst.b;
    }
    if (n < 2) return;
    if (pc) {
      if (program.code[pc].a != c.second) return;
      pc = Candidate::plus(program, pc);
      if (!pc || program.code[pc].a != c.first ||
          Candidate::plus(program, pc) != 0)
        return;
      trailing = true;
    }
    for (int i = 0; i < 256; ++i)
      classes[i] =
          program.sets[c.first].has(i) | (program.sets[c.second].has(i) << 1);
    word_size = n;
    scan.kernel = Scan::Anchored::context;
  }

  Capture paired(View s, size_t start, LiteralCursor& cursor) const {
    if (start >= s.size()) return {};
    View word(literal, word_size);
#ifdef REXC_DETAIL_AVX2
    if (scan.is(Scan::Literal::pair)) {
      auto pos = cursor.pair(s, start, word, filter.gap);
      if (pos == View::npos) return {};
      return s.substr(pos, word_size);
    }
#else
    (void)cursor;
#endif
    auto type = [&](size_t i) {
      return classes[static_cast<unsigned char>(s[i])];
    };
    size_t scan = start;
    while (s.size() - scan >= word_size + 2) {
#ifdef REXC_DETAIL_AVX2
      auto pos = cursor.pair(s, scan + 2, word, word_size - 1);
#else
      auto pos = scan_pair<false>(s, scan + 2, s.size() - word_size,
                                  word.front(), word.back(), word_size - 1);
      if (pos != View::npos && s.substr(pos, word_size) != word) {
        scan = pos - 1;
        continue;
      }
#endif
      if (pos == View::npos) break;
      scan = pos - 1;
      size_t first = pos, end = pos + word_size;
      if (type(first - 1) != 2) continue;
      do {
        --first;
      } while (first > start && type(first - 1) == 2);
      if (first == start || type(first - 1) != 1) continue;
      do {
        --first;
      } while (first > start && type(first - 1) == 1);
      if (trailing) {
        if (end == s.size() || type(end) != 2) continue;
        do {
          ++end;
        } while (end < s.size() && type(end) == 2);
        if (end == s.size() || type(end) != 1) continue;
        do {
          ++end;
        } while (end < s.size() && type(end) == 1);
      }
      return s.substr(first, end - first);
    }
    return {};
  }
#endif

  size_t run_max = 0;

  Capture counted(View s, Mode mode, size_t start) const {
    auto minimum = program.min_bytes;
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
    if (start >= s.size()) return {};
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    if (scan.paired()) {
      LiteralCursor cursor;
      return paired(s, start, cursor);
    }
#endif
    if (scan.is(Scan::Literal::folded_triple)) {
      LiteralCursor cursor;
      auto at = cursor.next<true>(s, start, literal);
      if (at == View::npos) return {};
      return s.substr(at, 3);
    }
    if (auto k = std::get_if<Scan::Class>(&scan.kernel)) {
      if (*k == Scan::Class::counted) return counted(s, Mode::search, start);
      if (*k == Scan::Class::run) {
        Capture result;
        scan_run(program, s, Mode::search, start, &result);
        return result;
      }
      auto pos = run.locate(program, s, start);
      if (pos != View::npos) return s.substr(pos, 1);
      return {};
    }
    if (auto k = std::get_if<Scan::Multi>(&scan.kernel)) {
      if (*k == Scan::Multi::keyed)
        return engine.get<KeyChoices>()->search(program, s, start);
      auto hit = alternatives.search(s, start);
      if (hit.empty()) return {};
      return hit;
    }
    if (scan.is(Scan::Anchored::ending)) {
      LiteralCursor cursor;
      return suffix.ending(program, s, start, cursor, classes);
    }
    if (scan.is(Scan::Anchored::fixed_tail)) {
      // A trailing singleton fixes the start one byte earlier.
      for (size_t i = start + 1; i < s.size(); ++i) {
        i = s.find(char(filter.byte), i);
        if (i == View::npos) break;
        if (classes[static_cast<unsigned char>(s[i - 1])])
          return s.substr(i - 1, 2);
      }
      return {};
    }
    if (scan.is(Scan::Direct::masked))
      return engine.get<FixedMask>()->search(s, start);
    if (scan.is(Scan::Direct::edge)) {
      if (edge.kind == EdgeScan::records)
        return edge.record_search(program, s, start, classes);
      return edge.search(program, s, start);
    }
    if (scan.is(Scan::Direct::fields)) {
      auto hit = delimited.search(program, s, start, classes);
      if (hit.empty()) return {};
      return hit;
    }
    return literal_search(s, start);
  }

  Capture literal_search(View s, size_t start) const {
    auto n = direct.length;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
    // In a short tail, a dense leading byte can cause one comparison
    // per lane. Test the opposite end before comparing the whole literal.
    constexpr size_t lanes = Alternatives::PrefixFilter::width;
    if (n > 1 && n < 16 && s.size() - start <= 2 * lanes &&
        s[start] == literal[0]) {
      if (n > s.size() - start) return {};
      const auto last = s.size() - n;
      for (; start <= last; ++start) {
        if (s[start + n - 1] == literal[n - 1] &&
            s.substr(start, n) == View(literal, n))
          return s.substr(start, n);
      }
      return {};
    }
#endif
#if defined(REXC_DETAIL_AVX2)
    if (s.size() - start <= 64 && s.size() - start >= 32 && n <= 32) {
      auto p = s.data() + start;
      auto len = s.size() - start;
      auto scan = [&](size_t i) {
        return unsigned(_mm256_movemask_epi8(_mm256_cmpeq_epi8(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)),
            _mm256_set1_epi8(literal[0]))));
      };
      if (n == 1) {
        if (auto lo = scan(0)) return s.substr(start + std::countr_zero(lo), 1);
        if (auto hi = scan(len - 32))
          return s.substr(s.size() - 32 + std::countr_zero(hi), 1);
        return {};
      }
      // The final vector ends exactly at the boundary. OR removes
      // duplicate candidate positions in the overlapping lanes.
      auto bits =
          std::uint64_t(scan(0)) | (std::uint64_t(scan(len - 32)) << (len - 32));
      while (bits) {
        size_t i = std::countr_zero(bits);

        if (i > len - n) break;
        if (n >= 16) {
          auto same = [&](size_t j) {
            return _mm_movemask_epi8(_mm_cmpeq_epi8(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + j)),
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(literal + j))));
          };
          if ((same(0) & same(n - 16)) == 65535) return s.substr(start + i, n);
        } else if (s.substr(start + i, n) == View(literal, n))
          return s.substr(start + i, n);
        bits &= bits - 1;
      }
      return {};
    }
#endif
    if (n == 1) {
#if defined(REXC_DETAIL_SSE2)
      auto len = s.size() - start;
      if (len < 16) {
        for (size_t i = start; i < s.size(); ++i)
          if (s[i] == literal[0]) return s.substr(i, 1);
        return {};
      }
      if (len < 32) {
        auto scan = [&](size_t i) {
          return unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(
              _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + i)),
              _mm_set1_epi8(literal[0]))));
        };
        auto hits = scan(start) | (scan(s.size() - 16) << (len - 16));
        if (hits) return s.substr(start + std::countr_zero(hits), 1);
        return {};
      }
#endif
      auto pos = s.find(literal[0], start);
      if (pos != View::npos) return s.substr(pos, 1);
      return {};
    }
    if (n > s.size() - start) return {};
    auto last = s.size() - n;
    View needle(literal, n);
    if (periodic && last - start >= 63 && literal[0] >= 'A' &&
        literal[0] <= 'Z') {
      // Continue with a single byte while probes are sparse. Dense
      // candidates switch to the periodic filter at the first untested start.
      size_t probes = 0, origin = start;
      while (start <= last) {
        auto at = sparse_byte(s.substr(0, last + 1), start, literal[0]);
        if (at == View::npos) return {};
        if (s[at + 1] == literal[1] && s.substr(at, n) == needle)
          return s.substr(at, n);
        start = at + 1;
        if (++probes > 8 + (start - origin) / 512) break;
      }
      if (start > last) return {};
    }
    if (periodic && last - start >= 63) {
      start = periodic_prefix(s, start, last, needle);
      if (start == View::npos) return {};
    }
#ifdef REXC_DETAIL_AVX2
    // Three- and four-byte scalar leads benefit from a selective interior
    // pair. Two-byte leads keep the existing byte-band skip.
    if (n > 8 && static_cast<unsigned char>(literal[0]) >= 224 &&
        filter.offset && filter.gap && last - start >= 64) {
      for (; start <= last; ++start) {
        auto i = scan_pair<false>(s, start + filter.offset, last + filter.offset,
                                  filter.byte, filter.second, filter.gap);
        if (i == View::npos) break;
        start = i - filter.offset;
        if (s.substr(start, n) == needle) return s.substr(start, n);
      }
      return {};
    }
    if (prefix_band >= 0 && last - start >= 4096)
      start = skip_bands(s, start, last, prefix_band);
#endif
#if defined(REXC_DETAIL_NEON)
    if (n >= 16 && last - start <= 48) {
      auto p = s.data();
      // Filter by the final byte, then verify each bounded candidate.
      auto c = vdupq_n_u8(literal[n - 1]);
      while (start <= last && last - start >= 15) {
        auto v =
            vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + start + n - 1));
        auto eq = vceqq_u8(v, c);
        auto bits =
            vget_lane_u64(
                vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)),
                0) &
            0x1111111111111111ULL;
        while (bits) {
          size_t i = start + std::countr_zero(bits) / 4;
          if (s.substr(i, n) == needle) return s.substr(i, n);
          bits &= bits - 1;
        }
        start += 16;
      }
      for (; start <= last; ++start)
        if (p[start + n - 1] == literal[n - 1] && s.substr(start, n) == needle)
          return s.substr(start, n);
      return {};
    }
    if (n >= 16 && last - start >= 128) {
      // Preserve subject alignment unless the needle begins with a run.
      // In that case the final byte can reject the entire run in one scan.
      size_t probe = literal[0] == literal[1] ? n - 1 : 0;
      start = sparse_byte(s.substr(probe, last + 1), start, literal[probe]);
      if (start == View::npos) return {};
      if (n <= 32) {
        // Two overlapping vectors cover the candidate without an external
        // comparison call. The candidate range bounds both loads.
        auto difference = [&](size_t j) {
          return veorq_u8(
              vld1q_u8(
                  reinterpret_cast<const std::uint8_t*>(s.data() + start + j)),
              vld1q_u8(reinterpret_cast<const std::uint8_t*>(literal + j)));
        };
        if (!vmaxvq_u8(vorrq_u8(difference(0), difference(n - 16))))
          return s.substr(start, n);
      } else if (s.substr(start, n) == needle)
        return s.substr(start, n);
      ++start;
    }
    // For common three-letter words use both alignments of the first
    // halfword. The outer pair alone admits too many false positives.
    if (scan.is(Scan::Literal::frequent_triple) && last - start >= 64) {
      // Check adjacent pairs at even and odd starts. Only load the
      // third stream when one of the two-byte predicates survives.
      auto pair =
          vdupq_n_u16(unsigned(literal[0]) | (unsigned(literal[1]) << 8));
      auto test = [&](const std::uint8_t* ptr) {
        return vceqq_u16(vreinterpretq_u16_u8(vld1q_u8(ptr)), pair);
      };
      for (; last - start >= 63; start += 64) {
        auto p = reinterpret_cast<const std::uint8_t*>(s.data() + start);
        auto mask = [&](size_t i) {
          return vorrq_u16(test(p + i), test(p + i + 1));
        };
        auto lo = vorrq_u16(mask(0), mask(16)),
             hi = vorrq_u16(mask(32), mask(48));
        if (vmaxvq_u16(vorrq_u16(lo, hi))) {
          for (size_t i = start; i < start + 64; ++i)
            if (s[i] == literal[0] && s[i + 1] == literal[1] &&
                s[i + 2] == literal[2])
              return s.substr(i, 3);
        }
        if (last - start == 63) return {};
      }
    }
#endif
    for (; start <= last; ++start) {
      start = filter.next(s, start, last);
      if (start == View::npos) break;
      auto candidate = s.substr(start, n);
      if (n == 3) {
        if (candidate[0] == literal[0] && candidate[1] == literal[1] &&
            candidate[2] == literal[2])
          return candidate;
      } else if (candidate == needle)
        return candidate;
    }
    return {};
  }

  Alternatives alternatives;
  ClassRun run;
  Window window;
  Delimited delimited;
  Sequence sequence;
  Separator separator;
  Suffix suffix;
  EdgeScan edge;
  std::array<size_t, 18> offsets{};

  std::unique_ptr<LargePlan> large;
  std::unique_ptr<Tagged> tagged;
  std::unique_ptr<HotLoops> hot;
  bool verify_fixed = false;
  std::unique_ptr<const SpanPlan> spans;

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
    size_t words = 4 * program.code.size() * program.names.size();
    size_t small[512];
    std::vector<size_t> local;
    auto scratch = small;
    if (words > 512) {
      auto& storage = reuse ? *reuse : local;
      storage.resize(words);
      scratch = storage.data();
    }
    execute<true>(program, s, mode, start, scratch, out, sequence.candidate,
                  resume);
  }

  // Generated code and lookup tables are immutable. Only the caller owns
  // capture offsets. On budget exhaustion resume at the next untried start.
  bool tagged_match(View s, Mode mode, size_t& start, Capture* out) const {
    if (start > s.size()) return true;
    size_t tags[inline_tags];
    size_t budget = s.size() - start;
    while (start <= s.size()) {
      if (mode == Mode::search) {
        start = sequence.locate(program, s, start);
        if (start == View::npos) return true;
      }
      if (tagged->k(s.substr(start), tagged->tables, tags)) {
        if (mode == Mode::full && tags[1] != s.size()) return true;
        for (size_t i = 0; i < program.names.size(); ++i)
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
    if (separators < 2 ||
        size_t(separators) >= std::size(alternatives.filter.offsets))
      return false;
    Alternatives plan;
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
    alternatives = plan;
    scan.kernel = Scan::Multi::choices;
    program.min_bytes = minimum;
    return true;
  }

  explicit Compiled(View s, bool native_enabled) {
    compile(s, native_enabled);
    if (edge.kind == EdgeScan::records && scan.is(Scan::Direct::edge))
      edge.classify(program, classes);
    probe = select_probe();
    range_start = select_range_start();
  }

  RangeStart select_range_start() const {
    if (direct.active && (direct.begin || direct.end) && !direct.run &&
        direct.length && program.names.size() == 1)
      return RangeStart::fixed;
    if (whole_search) return RangeStart::whole;
    if (compact) return RangeStart::compact;
    if (program.names.size() == 1 && probe == Probe::simple) {
      if (scan.is(Scan::Class::byte_class)) return RangeStart::short_class;
      if (scan.is(Scan::Literal::plain) && direct.length)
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
    if (fixed_pair && fixed_pair->length == 1 && scan.general())
      return RangeStart::short_pair;
    if (probe == Probe::branch) return RangeStart::branch;
    if (probe == Probe::ordered && prefilter.required.byte >= 0)
      return RangeStart::required;
    return RangeStart::normal;
  }

  Probe select_probe() const {
    if (separator.byte >= 0) return Probe::separator;
    if (!scan.general()) return Probe::simple;
    if (direct.active || verify_fixed) return Probe::direct;
    if (large && large->dictionary) return Probe::dictionary;
    if (large && !large->failure.empty()) return Probe::literal;
    if (sequence.end_run.length) return Probe::end_run;
    if (window.length) return Probe::window;
    if (lines.set >= 0) return Probe::lines;
    if (chain) return Probe::chain;
    if (one_pass && one_pass->anchored) return Probe::one_pass;
    if (whole_search && !large) return Probe::whole;
    if (engine.get<BranchFilter>()) return Probe::branch;
    if (engine.get<OrderedScan>()) return Probe::ordered;
    return Probe::general;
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
    Compiler cursor{s, true};
    if (direct.parse(cursor, filter, offsets)) {
      program.names = cursor.p.names;
      program.length = direct.length;
      if (direct.begin && direct.length) {
        anchored_width = direct.length;
        if (!filter.offset) initial = filter.byte;
      }
      if (direct.length && !direct.begin && !direct.end && !direct.run &&
          program.names.size() == 1) {
        scan.kernel = Scan::Literal::plain;
        for (size_t i = 0; i < direct.length; ++i) {
          auto r = direct.ranges[i];
          if (r.lo != r.hi) {
            scan.kernel = std::monostate{};
            break;
          }
          literal[i] = char(r.lo);
        }
        if (scan.is(Scan::Literal::plain)) {
          filter.prefer_rare(View(literal, direct.length));
          periodic = direct.length >= 7 && literal[0] != literal[1] &&
                     std::equal(literal, literal + 5, literal + 2);
#if defined(REXC_DETAIL_AVX2)
          if (direct.length >= 25 &&
              std::all_of(literal + 1, literal + 25, [&](char c) {
                return ((c ^ literal[0]) & 0xe0) == 0;
              }))
            prefix_band = literal[0] & 0xe0;
          if (direct.length >= 3 && literal[0] >= 'A' && literal[0] <= 'Z' &&
              literal[1] >= 'a' && literal[1] <= 'z' && filter.gap &&
              !filter.offset) {
            word_size = direct.length;
            scan.kernel = Scan::Literal::pair;
          }
#endif
          if (direct.length == 3 && literal[0] >= 'a' && literal[0] <= 'z')
            scan.kernel = Scan::Literal::triple;
#if defined(REXC_DETAIL_NEON)
          if (scan.is(Scan::Literal::triple) && letter_rank(literal[0]) >= 20 &&
              letter_rank(literal[1]) >= 20 && letter_rank(literal[2]) >= 20)
            scan.kernel = Scan::Literal::frequent_triple;
#endif
        }
      }
      save_names(s);
      if (native_enabled) native.build(program, direct);
      return;
    }
    filter = {};
    Compiler parser{s, true};
    parser.parse_tree();
    auto root = parser.tree[parser.root];
    if (root.op == Op::repeat && root.b > 0 && root.c >= root.b &&
        parser.tree[root.a].op == Op::byte) {
      // Keep the same expansion limit as the instruction compiler.
      parser.check(size_t(2 * root.c - root.b) < Compiler::dynamic_limit,
                   "expanded program too large");
      program = std::move(parser.p);
      program.min_bytes = root.b;
      auto& set = program.sets[parser.tree[root.a].a];
      if (root.b >= 32)
        for (int i = 0; i < 128; ++i)
          if (set.has(i)) run.masks[i & 15] |= 1 << (i >> 4);
      for (int i = 0; i < 256; ++i) classes[i] = set.has(i);
      run_max = root.c;
      scan.kernel = Scan::Class::counted;
      if (native_enabled) native.build(program, direct);
      return;
    }
    parser.lower_tree();
    empty_after = parser.empty_after;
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
    if (plan_choices(parser.p)) {
      program = std::move(parser.p);
      return;
    }
    const Analysis facts(parser.p);
    const Planner planner{facts};
    static_cast<Bounds&>(*this) = facts.bounds;
    prefilter.first = facts.first;
    prefilter.second = facts.second;
    bool chunks = parser.p.names.size() == 1 && edge.chunks(parser);
    const auto& graph = parser.p;
    if (engine.empty() && planner.prefer_ordered(parser.has_boundary))
      planner.ordered(engine, graph, [&](int id) { return graph.sets[id]; });
    // finish() appends DFA rows and columns, preserving the lowered
    // instruction and predicate indices used by the verifier.
    program = (planner.prefer_tagged(graph) || engine.get<OrderedScan>())
                  ? std::move(parser.p)
                  : parser.finish();
    if (chunks && scan.general()) scan.kernel = Scan::Direct::edge;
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

  // Complete verifiers need neither graph analysis nor a separate
  // batch scanner for fixed-width pairs. Reuse partial key analysis
  // for a search-only plan if no literal list applies.
  bool plan_choices(const Program& p) {
    if (p.names.size() != 1 || p.code[p.entry].op != Op::alt) return false;
    KeyChoices plan;
    const bool keyed = plan.collect(p, p.entry) && plan.within_budget();
    const bool complete = keyed && plan.standalone();
    if (!complete) {
      if (p.code.size() > limit) return false;
      FixedPair pair;
      if (pair.build(p, classes)) fixed_pair = std::make_unique<FixedPair>(pair);
      alternatives = Alternatives(p);
      if (alternatives.count) {
        scan.kernel = Scan::Multi::choices;
        return true;
      }
    }
    if (!keyed) return false;
    plan.refine(p);
    scan.kernel = Scan::Multi::keyed;
    engine.set(std::make_unique<KeyChoices>(plan));
    return complete;
  }

  void plan_search(const Planner& planner, bool boundary, bool anchor,
                   bool chunks, bool native_enabled) {
    const auto& facts = planner.facts;
    if (!program.straight && program.names.size() > 1 &&
        program.code[program.entry].op == Op::begin) {
      OnePass plan;
      if (plan.build(program, true, native_enabled))
        one_pass = std::make_unique<OnePass>(std::move(plan));
    }
    if ((!one_pass || !one_pass->native) && program.names.size() > 1 &&
        program.names.size() <= 9) {
      auto first = program.code[program.entry];
      if (first.op == Op::begin) {
        CaptureChain plan;
        if (plan.build(program))
          chain = std::make_unique<CaptureChain>(std::move(plan));
      } else if (first.op == Op::boundary && !first.a &&
                 program.code.size() <= limit) {
        WordChoices plan;
        if (plan.collect(program, first.b))
          word_choices = std::make_unique<WordChoices>(plan);
      }
    }
    planner.select(
        engine, program, boundary, [&](int id) { return program.sets[id]; },
        [&]() -> const auto& { return program.sets; }, false);
    universal = SpanPlan::universal(program);
    if (engine.empty() && facts.compact && program.names.size() <= 9 &&
        program.code[facts.entry].op == Op::alt &&
        (facts.captured || !alternatives.count)) {
      BranchFilter plan;
      if (plan.collect(program, facts.entry)) {
        plan.prepare(program);
        engine.set(std::make_unique<BranchFilter>(plan));
      }
    }
    if (engine.empty() && !one_pass && facts.captured && !program.straight)
      prefilter.build(program);
    if (engine.empty() && !one_pass && program.names.size() == 2 &&
        program.code[program.entry].op != Op::save) {
      ChoiceWindow w;
      if (w.build(program))
        engine.set(std::make_unique<ChoiceWindow>(std::move(w)));
    }
    bool prefix_pair = false;
    if (facts.alternatives() && scan.general() && engine.empty()) {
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

  void plan_table(bool native_enabled) {
    run = ClassRun(program);
    if (run.head < 0 && run.tail >= 0 && program.straight &&
        program.names.size() == 1)
      scan.kernel = Scan::Class::byte_class;
    if (program.run_set >= 0 && program.minimum) scan.kernel = Scan::Class::run;
    if (!program.straight) {
      sequence = Sequence(program);
      separator.build(program);
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
      build_context();
#endif
      if (!sequence.valid) {
        suffix = Suffix(program);
        if (suffix.length == 3) {
          for (int i = 0; i < 256; ++i)
            classes[i] = program.sets[suffix.body].has(i);
          scan.kernel = Scan::Anchored::ending;
        }
        if (!suffix.length) {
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
          if (delimited.length && delimited.rest >= 0) {
            scan.kernel = Scan::Direct::fields;
            for (int c = 0; c < 256; ++c)
              classes[c] = program.sets[delimited.rest].has(c);
          }
        }
      }
    }
    if (program.straight) {
      sparse.build(program);
      filter = fixed_filter(program);
      if (program.names.size() == 1 && program.code.size() == 4 &&
          program.length == 3 && filter.fold) {
        size_t n = 0;
        for (int pc = program.entry; pc; pc = program.code[pc].b) {
          Starts pair(program.sets[program.code[pc].a]);
          if (pair.a < 'A' || pair.a > 'Z' || pair.b != pair.a + 32) break;
          literal[n++] = char(pair.b);
        }
        if (n == 3) scan.kernel = Scan::Literal::folded_triple;
      }
      if (program.length >= 4 && program.length <= 64 && filter.byte < 0 &&
          scan.general() && engine.empty() && program.names.size() == 1) {
        auto plan = std::make_unique<FixedMask>();
        if (plan->build(
                program, [&](int id) { return program.sets[id]; }, 256)) {
          engine.set(std::move(plan));
          scan.kernel = Scan::Direct::masked;
        }
      }
      auto first = program.code[program.entry];
      if (program.names.size() == 1 && program.length == 2 &&
          first.op == Op::byte && program.code[first.b].op == Op::byte &&
          !program.code[first.b].b && filter.byte >= 0 && filter.offset == 1) {
        for (int i = 0; i < 256; ++i) classes[i] = program.sets[first.a].has(i);
        scan.kernel = Scan::Anchored::fixed_tail;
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
    if (scan.general()) {
      edge.build(program);
      if (edge.kind != EdgeScan::none) scan.kernel = Scan::Direct::edge;
    }
    if (native_enabled) {
#ifdef REXC_DETAIL_NATIVE
      if (!program.straight && !window.length && program.names.size() == 1)
        pending_native.store(true, std::memory_order_relaxed);
      else
#endif
        native.build(program, direct);
#ifdef REXC_DETAIL_NATIVE
      if (program.width <= 64 && program.names.size() == 1 &&
          !program.straight && !sequence.valid && sequence.candidate.byte < 0 &&
          !sequence.candidate.anchored && scan.general())
        // A back edge is necessary for a path to survive an unbounded
        // cycle. Keep acyclic programs on the branch-free cache walker.
        for (size_t i = 1; i < program.code.size(); ++i) {
          auto n = program.code[i];
          if (n.op == Op::alt && n.a >= int(i)) {
            hot = std::make_unique<HotLoops>();
            break;
          }
        }
      if (sequence.valid && !sequence.end_run.length &&
          !sequence.separated.right && scan.general()) {
        auto t = std::make_unique<Tagged>();
        if (t->build(program, true)) tagged = std::move(t);
      }
      if (program.straight && native.get() && program.names.size() <= 9)
        verify_fixed = std::none_of(
            program.code.begin(), program.code.end(),
            [](Node n) { return n.op == Op::begin || n.op == Op::end; });
#endif
    }
  }
};

}  // namespace rexc::detail

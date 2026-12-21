#pragma once
#include "../api/bytes_dynamic.hh"
#include "ascii_tags.hh"
#include "scalar_chain.hh"
#include "scalar_choices.hh"
#include "scalar_columns.hh"
#include "scalar_gap.hh"
#include "scalar_interior.hh"
#include "scalar_keywords.hh"
#include "scalar_literal.hh"
#include "scalar_mask.hh"
#include "scalar_prefix.hh"
#include "scalar_rows.hh"
#include "scalar_run.hh"
#include "scalar_single.hh"
#include "scalar_words.hh"
#include "unicode_set.hh"

// Unicode matching over UTF-8. Only bytes.hh omits the property tables.
namespace rexc::unicode::impl {

struct Cursor {
  const Alphabet& alphabet;
  size_t next = 0;
  int value = -1;

  void read(View text, size_t pos) {
    next = pos;
    value = pos == text.size() ? -1 : utf8::impl::scalar(text, next);
    if (value < 0) next = pos + 1;
  }

  bool accepts(int id) const { return alphabet.sets[id].has(value); }

  bool boundary(View s, size_t pos) const {
    int left = utf8::impl::previous(s, pos).value;
    return word(left) != word(value);
  }
};

// Upper bound on adjacent ASCII space/word pairs before the first
// required digit. A homogeneous loop cannot contribute an internal pair
// unless its predicate admits both bytes. Unproved cycles disable skipping.
inline int prefix_bound(const detail::Program& p, const Alphabet& alphabet) {
  using detail::Op;
  constexpr int unknown = 10000;
  std::vector<int> costs(p.code.size());
  for (int pc = 1; pc < int(p.code.size()); ++pc) {
    auto n = p.code[pc];
    int cost = costs[n.b];
    if (n.op == Op::byte) {
      auto& x = alphabet.sets[n.a];
      if (!x.spans.empty() && x.spans.front().lo >= '0' &&
          x.spans.back().hi <= '9')
        cost = 0;
      else
        cost += x.ascii.has(' ');
    } else if (n.op == Op::alt || n.op == Op::lazy) {
      if (n.a < pc)
        cost = std::max(cost, costs[n.a]);
      else {
        auto child = p.code[n.a];
        if (child.op != Op::byte || child.b != pc)
          cost = unknown;
        else if (auto& set = alphabet.sets[child.a].ascii; set.has(' ')) {
          ++cost;
          for (int c = 0; c < 128; ++c)
            if (detail::word(c) && set.has(c)) cost = unknown;
        }
      }
    }
    costs[pc] = cost;
  }
  return costs[p.entry] < 16 ? costs[p.entry] : -1;
}

struct DigitCursor : Cursor {
  int pairs;
  size_t until = 0;

  size_t skip(View s, size_t pos) {
    if (pos < until) return pos;
    size_t end = pos;
    while (end < s.size() && !detail::digit(s[end])) ++end;
    if (end == s.size()) return View::npos;
    until = end + 1;
    int remaining = pairs;
    for (size_t i = end; i > pos; --i)
      if (s[i - 1] == ' ' && detail::word(s[i]) && !remaining--) return i;
    return pos;
  }
};

struct MixedCursor : Cursor {
  unsigned char byte = 0;
  size_t remaining = 0;

  void read(View s, size_t pos) {
    Cursor::read(s, pos);
    if (pos < s.size()) byte = static_cast<unsigned char>(s[pos]);
    remaining = next - pos - 1;
    next = pos + 1;
  }

  bool accepts(int id) const {
    auto& set = alphabet.sets[id];
    return set.raw ? set.ascii.has(byte) : set.has(value);
  }

  size_t delay(int id) const { return alphabet.sets[id].raw ? 0 : remaining; }
};

inline bool valid_text(View s) {
  for (size_t pos = 0; pos < s.size();) {
    if (s.size() - pos >= 32 && detail::FixedMask::ascii_block(s.data() + pos)) {
      pos += 32;
      continue;
    }
    size_t until = pos + std::min<size_t>(32, s.size() - pos);
    do {
      if (utf8::impl::scalar(s, pos) < 0) return false;
    } while (pos < until);
  }
  return true;
}

// The parser frequently sees the same scalar, escape or bracket
// expression many times. Reuse its normalized ranges within this parse.
// A hash collision costs a comparison and cannot select a different atom.
struct ParsingAlphabet : Alphabet {
  struct Entry {
    size_t at;
    int id;
    unsigned char length, flags;
  };

  Entry entries[64];
  std::uint64_t used = 0;

  int operator()(Compiler& c) {
    if (c.pattern.size() < 8 || c.pos >= c.pattern.size())
      return Alphabet::operator()(c);
    size_t at = c.pos;
    auto first = static_cast<unsigned char>(c.pattern[at]);
    unsigned hash = first;
    if (first == '[' || first == '\\' || first >= 128) {
      for (size_t i = 1;
           i < (first == '[' ? 5u : 2u) && at + i < c.pattern.size(); ++i)
        hash = hash * 33 + static_cast<unsigned char>(c.pattern[at + i]);
    }
    unsigned flags = c.insensitive | (c.dot_all << 1) | (c.extended << 2);
    auto slot = (hash ^ (flags * 19)) & 63;
    auto bit = std::uint64_t{1} << slot;
    auto& e = entries[slot];
    if ((used & bit) && e.flags == flags &&
        (e.length == 1 ? c.pattern[at] == c.pattern[e.at]
                       : c.pattern.substr(at).starts_with(
                             c.pattern.substr(e.at, e.length)))) {
      c.pos += e.length;
      return e.id;
    }
    int id = Alphabet::operator()(c);
    if (c.pos - at <= 255) {
      e = {at, id, static_cast<unsigned char>(c.pos - at),
           static_cast<unsigned char>(flags)};
      used |= bit;
      sets[id].interned = true;
    }
    return id;
  }
};

struct Plan {
  std::string source;
  detail::Program program;
  Alphabet alphabet;
  bool allow_jit;
  std::optional<bytes::Regex> byte_plan;
  detail::SearchEngine engine;
  detail::DeferredRows<ScalarRows> rows;

  bool whole_run() const {
    return anchored && run.set >= 0 && program.code.size() == 1;
  }

  bool fits(size_t bytes) const {
    return bytes >= program.min_bytes && bytes <= max_width;
  }

#ifdef REXC_DETAIL_NEON
  // A mandatory raw interval only needs a witness, not a byte offset.
  // At an alphabet edge, a block minimum or maximum is an exact test.
  template <bool Low>
  static bool contains_extreme(View text, unsigned char bound) {
    auto reduce = [](uint8x16_t a, uint8x16_t b) {
      if constexpr (Low) return vminq_u8(a, b);
      return vmaxq_u8(a, b);
    };
    auto present = [&](uint8x16_t v) {
      if constexpr (Low) return vminvq_u8(v) <= bound;
      return vmaxvq_u8(v) >= bound;
    };
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(text.data());
    auto block = [&](size_t at) {
      auto lo = reduce(vld1q_u8(bytes + at), vld1q_u8(bytes + at + 16));
      auto hi = reduce(vld1q_u8(bytes + at + 32), vld1q_u8(bytes + at + 48));
      return present(reduce(lo, hi));
    };
    const auto last = text.size() - 64;
    for (size_t at = 0; at < last; at += 64)
      if (block(at)) return true;
    return block(last);
  }
#endif

  // A mandatory scalar consumes at least one byte. Raw bytes before
  // that lower bound cannot satisfy a later predicate, even inside a
  // multibyte sequence. Leave alternatives to the ordered threads.
  bool possible_mixed(View text) const {
    size_t offset = 0;
    for (int pc = program.entry; pc;) {
      auto n = program.code[pc];
      if (n.op == detail::Op::save) {
        pc = n.b;
        continue;
      }
      if (n.op != detail::Op::byte) break;
      const auto& set = alphabet.sets[n.a];
      if (set.raw) {
        detail::Interval range(set.ascii);
#ifdef REXC_DETAIL_NEON
        if (offset < text.size() && text.size() - offset >= 64) {
          if (!range.lo && range.hi >= 0)
            return contains_extreme<true>(text.substr(offset), range.hi);
          if (range.hi == 255)
            return contains_extreme<false>(text.substr(offset), range.lo);
        }
#endif
        return range.hi < 0 ||
               (offset < text.size() &&
                detail::next_in(text, offset, range) != View::npos);
      }
      detail::ClassRepeat run(program, pc);
      offset += run.minimum;
      if (run.next >= pc) break;
      pc = run.next;
    }
    return true;
  }

  template <bool Tagged>
  void mixed_threads(View text, detail::Mode mode, size_t pos,
                     detail::Capture* out, std::vector<size_t>& scratch) const {
    if (mode == detail::Mode::search && !possible_mixed(text.substr(pos)))
      return;
    detail::LargePlan::threads<Tagged>(program, text, mode, pos, out, scratch,
                                       MixedCursor{{alphabet}});
  }

  bool possible(View text) const {
    if (!fits(text.size())) return false;
    auto ordered = engine.get<detail::OrderedScan>();
    return !ordered || ordered->possible(text);
  }

  std::unique_ptr<Interior> interior;
  std::unique_ptr<ScalarMask> mask;
  std::unique_ptr<const ScalarLiteral> word_literal;
  std::unique_ptr<ScalarChoices> choices;
  std::unique_ptr<detail::AsciiTags> tags;
  bool anchored = false;
  bool any_line_scalar = false;
  std::unique_ptr<ScalarChain> chain;
  std::unique_ptr<const ScalarGap> gap;
  int pairs = -1;
  detail::Prefilter prefilter;
  size_t max_width = View::npos;
  ScalarRun run;
  ScalarWords words;
  std::unique_ptr<WordAlternatives> word_alts;
  PaddedKeywords padded;
  std::unique_ptr<ScalarPrefix> prefix;
  std::unique_ptr<ScalarSingle> singles;
  std::unique_ptr<ScalarColumns> columns;
  std::unique_ptr<detail::CountDfa> ascii_counter;
  int last_ascii = -1;
  int excluded = -1;
  bool non_ascii_tail = false, uniform_interior = false;
  unsigned char suffix_step = 1;
  detail::Filter pair;
  int pair_pc = 0;
  size_t pair_width = 0;
  detail::LineRun lines;

  bool boundary_at(View text, size_t pos) const {
    Cursor cursor{alphabet};
    cursor.read(text, pos);
    return cursor.boundary(text, pos);
  }

  detail::Capture search_line(View text, size_t pos) const {
    return lines.search(text, pos,
                        [&](View line) { return accepts_line(line); });
  }

  bool accepts_line(View line) const {
    // LineRun has already checked the minimum byte length. For zero
    // or one required scalar, validity is the only remaining test.
    if (any_line_scalar) return valid_text(line);
    const auto& set = alphabet.sets[lines.set];
    size_t count = 0;
    for (size_t i = 0; i < line.size(); ++count)
      if (!set.has(utf8::impl::scalar(line, i))) return false;
    return count >= lines.minimum;
  }

  // Consecutive scalars with a known encoded width have stable relative
  // byte offsets. Extract two invariant bytes even when an earlier scalar
  // has a variable width, or a Unicode fold has more than two variants.
  void select_pair() {
    detail::Filter f;
    bool folded = false;
    int region = program.entry;
    size_t offset = 0;
    for (int pc = program.entry; pc; pc = program.code[pc].b) {
      const auto& spans = alphabet.sets[program.code[pc].a].spans;
      if (spans.empty()) return;
      auto n = utf8::impl::width(spans.front().lo);
      if (n != utf8::impl::width(spans.back().hi)) {
        f = {};
        folded = false;
        region = program.code[pc].b;
        offset = 0;
        continue;
      }
      if (spans.size() <= 4) {
        auto encode = [&](unsigned c) {
          return n == 1 ? c : ScalarBlock::encode(c, n);
        };
        auto value = encode(spans.front().lo);
        unsigned diff = 0;
        for (auto range : spans) {
          if (range.hi - range.lo > 3) {
            diff = ~0u;
            break;
          }
          for (int c = range.lo; c <= range.hi; ++c) diff |= value ^ encode(c);
        }
        // A lead byte usually identifies an entire script. Prefer the
        // final byte, except for a lone embedded multibyte literal.
        if (!(diff & 0xdf)) {
          f.add(value & 255, offset + n - 1);
          folded |= (diff & 32) != 0;
        }
        if (!diff && n > 1 && !pair_width) {
          pair = {int(value >> (8 * (n - 1))), 0, int(value & 255),
                  size_t(n - 1)};
          pair_pc = pc;
          pair_width = n;
        }
      }
      offset += n;
      if (f.gap && f.gap >= pair.gap) {
        pair = f;
        if (folded) {
          pair.fold = true;
          pair.byte |= 32;
          pair.second |= 32;
        }
        pair_pc = region;
        pair_width = offset;
      }
    }
  }

  detail::Capture fixed(View s, size_t pos) const {
    if (s.size() - pos < pair_width) return {};
    auto last = s.size() - pair_width;
    for (size_t i = pos; i <= last; ++i) {
      i = pair.next(s, i, last);
      if (i == View::npos) break;
      auto next = i;
      int pc = pair_pc;
      while (pc && next < s.size() &&
             alphabet.sets[program.code[pc].a].has(utf8::impl::scalar(s, next)))
        pc = program.code[pc].b;
      if (pc) continue;
      // This kernel is built only for a straight sequence emitted in
      // reverse order. The verified suffix has a unique predecessor.
      size_t start = i;
      for (pc = pair_pc + 1; pc <= program.entry; ++pc) {
        auto prev = utf8::impl::previous(s, start, pos);
        if (!alphabet.sets[program.code[pc].a].has(prev.value)) break;
        start = prev.start;
      }
      if (pc > program.entry) return s.substr(start, next - start);
    }
    return {};
  }

  void analyze(const Compiler& c) {
    if (alphabet.mixed) return;
    if (program.names.size() > 1) {
      run.choices(c, alphabet);
      return;
    }
    auto root = c.tree[c.root];
    if (root.op == detail::Op::repeat && root.c > 0 &&
        c.tree[root.a].op == detail::Op::byte) {
      run.set = c.tree[root.a].a;
      run.minimum = root.b;
      run.maximum = root.c;
      return;
    }
    if (program.run_set >= 0) {
      run.set = program.run_set;
      run.minimum = program.minimum;
      run.maximum = View::npos;
      return;
    }
    // A fixed scalar sequence is emitted in reverse order. Either count
    // one homogeneous run or anchor at a selective final ASCII byte.
    if (!program.straight || !program.length ||
        program.length + 1 != program.code.size())
      return;
    int id = program.code[1].a;
    bool same = true;
    for (size_t i = 1; i < program.code.size(); ++i) {
      auto n = program.code[i];
      if (n.op != detail::Op::byte || size_t(n.b) != i - 1) return;
      same &= n.a == id;
    }
    if (same) {
      run.set = id;
      run.minimum = run.maximum = program.length;
    } else if (program.length <= 128) {
      select_pair();
      auto& set = alphabet.sets[id];
      for (int i = 0; i < 128; ++i)
        if (set.ascii.has(i)) {
          if (last_ascii >= 0) {
            last_ascii = -1;
            return;
          }
          last_ascii = i;
        }
      non_ascii_tail = !set.spans.empty() && set.spans.back().hi >= 128;
      if (last_ascii >= 0 && !non_ascii_tail && !pair_width &&
          program.length >= 8) {
        uniform_interior = true;
        for (size_t j = 3; j < program.length; ++j)
          uniform_interior &= program.code[j].a == program.code[2].a;
      }
      // A failed ASCII tail excludes every later alignment that would
      // put it in a preceding predicate which rejects it. Each intervening
      // scalar occupies at least one byte, even in mixed-width text.
      if (last_ascii >= 0 && !non_ascii_tail && !pair_width)
        while (suffix_step < program.length &&
               !alphabet.sets[program.code[suffix_step + 1].a].ascii.has(
                   last_ascii))
          ++suffix_step;
    }
  }

  detail::Capture suffix(View s, size_t pos) const {
    for (size_t i = pos + program.length - 1; i < s.size(); i += suffix_step) {
      if (!non_ascii_tail) {
        i = detail::next_tail<false>(s, i, char(last_ascii), suffix_step);
        if (i == View::npos) break;
        auto prev = static_cast<unsigned char>(s[i - 1]);
        if (prev < 128 && !alphabet.sets[program.code[2].a].ascii.has(prev)) {
          // This ASCII predecessor always rules out the same tail.
          // Skip every such pair in one pass, including packet seams.
          size_t next = i + suffix_step;
          while (s.size() >= next + 32) {
            auto ptr = s.data() + next;
            auto hits = detail::ByteMask::equal(ptr, last_ascii) &
                        ~detail::ByteMask::equal(ptr - 1, prev);
            if (hits) {
              next += std::countr_zero(hits);
              break;
            }
            next += 32;
          }
          i = next - suffix_step;
          continue;
        }
      } else if (static_cast<unsigned char>(s[i]) < 128 && s[i] != last_ascii)
        continue;
      // A singleton ASCII tail was already proved by next_tail.
      size_t end = i + 1;
      if (non_ascii_tail) {
        end = i;
        if (!alphabet.sets[program.code[1].a].has(utf8::impl::scalar(s, end)))
          continue;
      }
      size_t start = i, pc = 2;
      while (pc <= program.length && start > pos) {
        // Scalar and byte alignments agree within ASCII blocks. Never
        // consume the first predicate as part of the uniform interior.
        if (uniform_interior && pc < program.length && start >= 32 &&
            detail::FixedMask::ascii_block(s.data() + start - 32)) {
          auto& middle = alphabet.sets[program.code[2].a].ascii;
          auto bits = detail::ByteMask{middle}.mask(s.data() + start - 32);
          size_t n = std::min<size_t>(32, program.length - pc);
          if (size_t(std::countl_one(bits)) < n) break;
          start -= n;
          pc += n;
          continue;
        }
        auto [prev, c] = utf8::impl::previous(s, start, pos);
        if (!alphabet.sets[program.code[pc].a].has(c)) break;
        start = prev;
        ++pc;
      }
      if (pc > program.length) return s.substr(start, end - start);
    }
    return {};
  }

  // All three kernels consume a nonzero, fixed number of scalars.
  bool fixed_width() const {
    return mask || word_literal || pair_width || last_ascii >= 0;
  }

  detail::Capture fixed_span(View text, size_t pos) const {
    if (word_literal) return word_literal->search(text, pos, word);
    if (mask) return mask->search(alphabet, text, pos);
    if (pair_width) return fixed(text, pos);
    return suffix(text, pos);
  }

  ScalarSingle* single_scanner(View s, bool counting = false) const {
    if (!singles ||
        (s.size() < 4096 && (!counting || !singles->counter.reused())))
      return nullptr;
    std::call_once(singles->once, [&] { singles->build(program, alphabet); });
    return singles->ids.empty() ? nullptr : singles.get();
  }

  size_t start_offset(View s, size_t pos) const {
    return alphabet.mixed ? pos : utf8::impl::boundary(s, pos);
  }

  bool try_byte_plan(View pattern) {
    using utf8::impl::CompilePath;
    auto path = utf8::impl::compile_path(pattern);
    if (path == CompilePath::scalar) return false;

    utf8::impl::Lower lowered{pattern};
    if (path == CompilePath::lower) {
      lowered.build();
      pattern = lowered.view();
    }
    auto result =
        allow_jit ? bytes::compile(pattern) : bytes::compile(pattern, no_jit);
    if (!result) return false;
    byte_plan = *result;
    return true;
  }

  explicit Plan(View pattern, bool allow_jit = true) : allow_jit(allow_jit) {
    if (try_byte_plan(pattern)) return;
    Compiler c{pattern, true};
    ParsingAlphabet parsed;
    // Large alternations usually have many branches but reuse a small
    // alphabet. Reserve their common working sets once, with a cap.
    if (pattern.size() > 512) {
      c.pending.reserve(64);
      parsed.sets.reserve(32);
    }
    c.parse_tree(&parsed);
    alphabet = std::move(parsed);
    for (size_t i = 1; i < c.p.names.size(); ++i) {
      auto& name = c.p.names[i];
      auto offset = source.size();
      source.append(pattern.substr(name.offset, name.length));
      name.offset = offset;
    }
    if (!alphabet.mixed) {
      if (auto repeat = c.counted_repeat(32)) {
        program = std::move(c.p);
        program.min_bytes = repeat->minimum;
        run.minimum = repeat->minimum;
        run.maximum = repeat->maximum;
        run.set = repeat->set;
        if (repeat->whole) {
          anchored = true;
          max_width = 4 * repeat->maximum;
          return;
        }
        run.prepare(alphabet.sets[run.set]);
        return;
      }
    }
    c.lower_tree();
    program = std::move(c.p);
    // A literal pair or a selective tail already supplies a complete
    // scanner. Straight, assertion-free sequences require no graph plan.
    const bool simple = program.straight && program.names.size() == 1 &&
                        !c.has_anchor && !c.has_boundary && !alphabet.mixed;
    if (simple) {
      analyze(c);
      if (fixed_width()) return;
    }
    if (c.line_anchors && !alphabet.mixed) {
      lines = detail::LineRun::detect(
          program, [&](int id) { return alphabet.sets[id].has(10); });
      if (lines.set >= 0 && lines.minimum <= 1) {
        const auto& ranges = alphabet.sets[lines.set].spans;
        any_line_scalar = ranges.size() == 2 && ranges[0].lo == 0 &&
                          ranges[0].hi == 9 && ranges[1].lo == 11 &&
                          ranges[1].hi == 0x10ffff;
      }
    }
    // A whole word has a complete scanner without graph analysis.
    if (c.has_boundary) {
      words.build(program, alphabet);
      if (words.minimum) return;
    }
    const detail::Analysis facts(program, alphabet.sets.size());
    const detail::Planner planner{facts};
    auto& required = prefilter.required;
    auto build_required = [&] {
      prefilter.witness(
          program,
          [&](int id) {
            auto& v = alphabet.sets[id].spans;
            return v.empty() ? Interval{-1, -1}
                             : Interval{v.front().lo, v.back().hi};
          },
          [&](int id) { return alphabet.sets[id].ascii; });
    };
    if (ScalarChain::supports(program, alphabet)) {
      // Reject lines missing a mandatory literal before constructing a match.
      // Spaces are common delimiters and rarely filter a line.
      build_required();
      if (required.byte == ' ') required = {};

      anchored = true;
      chain = std::make_unique<ScalarChain>(program, alphabet);
      return;
    }
    if (facts.captured && facts.anchored && !program.straight) {
      auto path = ScalarGap::inspect(program, alphabet.mixed, [&](int id) {
        return Spans(alphabet.sets[id].spans);
      });
      if (path.groups) {
        anchored = true;
        gap = std::make_unique<ScalarGap>(path);
        return;
      }
    }
    if (ScalarSingle::supports(program, alphabet))
      singles = std::make_unique<ScalarSingle>();
    if (c.has_boundary && padded.build(program, alphabet)) return;
    if (c.has_boundary && !alphabet.mixed && !facts.captured) {
      auto literal = ScalarLiteral::build(
          program, [&](int id) { return Spans(alphabet.sets[id].spans); }, word);
      if (literal.width) {
        word_literal = std::make_unique<ScalarLiteral>(literal);
        return;
      }
    }
    if (c.has_boundary && program.names.size() > 1) {
      auto alt = std::make_unique<WordAlternatives>();
      if (alt->build(program, alphabet)) {
        // Each disjoint word width selects its capture directly. No
        // secondary prefix or tag plan is needed for iteration.
        word_alts = std::move(alt);
        return;
      }
    }
    if (!alphabet.mixed && !program.straight && !facts.captured &&
        program.run_set < 0 && facts.compact) {
      if (facts.alternatives()) {
        ScalarChoices candidates;
        if (candidates.collect(program, alphabet, program.entry))
          choices = std::make_unique<ScalarChoices>(std::move(candidates));
      }
      Interior scan;
      if (scan.collect(program, alphabet, program.entry))
        interior = std::make_unique<Interior>(std::move(scan));
    }
    if (!alphabet.mixed && !program.straight && facts.compact &&
        !facts.anchored && !interior && !choices) {
      ScalarPrefix candidate;
      if (candidate.build(c, alphabet))
        prefix = std::make_unique<ScalarPrefix>(std::move(candidate));
    }
    if (prefix && c.line_anchors && !facts.captured &&
        program.code[program.entry].op == detail::Op::begin &&
        program.code[program.entry].a && !prefix->batch)
      prefix->batch = std::make_unique<ScalarBatch>();
    if (!simple) analyze(c);
    if (run.set >= 0) {
      auto& set = alphabet.sets[run.set];
      if (!set.spans.empty()) {
        auto lo = set.spans.front().lo;
        auto width = utf8::impl::width(lo);
        program.min_bytes = std::max(program.min_bytes, run.minimum * width);
      }
      run.prepare(set);
      if (!run.minimum && run.maximum == View::npos && set.spans.size() == 2) {
        auto x = set.spans[0], y = set.spans[1];
        if (!x.lo && x.hi < 127 && x.hi + 2 == y.lo && y.hi == 0x10ffff)
          excluded = x.hi + 1;
      }
      return;
    }
    if (!alphabet.mixed)
      planner.select(
          engine, program, c.has_boundary,
          [&](int id) {
            const auto& set = alphabet.sets[id];
            if (!set.spans.empty() && set.spans.back().hi >= 128)
              return detail::Bits{};
            return set.ascii;
          },
          [&] {
            std::vector<detail::Bits> bytes;
            bytes.reserve(facts.columns);
            for (auto& x : alphabet.sets) bytes.push_back(x.ascii);
            return bytes;
          },
          true);
    if (engine.empty() && !alphabet.mixed && !facts.compact &&
        !program.straight && program.min_bytes) {
      auto table = std::make_unique<ScalarColumns>();
      if (table->build(program, alphabet)) columns = std::move(table);
    }
    if (!engine.get<detail::Keywords>() && !alphabet.mixed) build_required();
    if (required.byte == detail::Required::digits)
      pairs = prefix_bound(program, alphabet);
    if (!alphabet.mixed && program.straight && !pair_width && last_ascii < 0 &&
        program.names.size() == 1 && program.length <= 64) {
      auto m = std::make_unique<ScalarMask>();
      if (m->build(
              program, [&](int id) { return alphabet.sets[id].ascii; }, 128))
        mask = std::move(m);
    }
    if (!alphabet.mixed && !singles && !columns && !fixed_width() &&
        !words.minimum && run.set < 0 && lines.set < 0 && program.min_bytes)
      ascii_counter = std::make_unique<detail::CountDfa>();
    anchored = facts.anchored;
    if (!alphabet.mixed && engine.empty() && !choices && !mask && !interior &&
        (facts.captured || anchored))
      planner.ordered(engine, program,
                      [&](int id) { return alphabet.sets[id].ascii; });
    if (engine.get<detail::OrderedScan>() &&
        program.names.size() > detail::inline_slots &&
        program.names.size() <= detail::AsciiTags::slots)
      tags = std::make_unique<detail::AsciiTags>();
    int pc = program.entry;
    if (program.code[pc].op == detail::Op::begin && !c.line_anchors) {
      size_t width = 0;
      pc = program.code[pc].b;
      while (program.code[pc].op == detail::Op::byte) {
        width += 4;
        pc = program.code[pc].b;
      }
      if (program.code[pc].op == detail::Op::end && !program.code[pc].b)
        max_width = width;
    }
  }
};

}  // namespace rexc::unicode::impl

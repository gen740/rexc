#pragma once
#include "utf8_dynamic.hh"
#include "detail/ascii_tags.hh"
#include "detail/scalar_chain.hh"
#include "detail/scalar_choices.hh"
#include "detail/scalar_columns.hh"
#include "detail/scalar_interior.hh"
#include "detail/scalar_keywords.hh"
#include "detail/scalar_mask.hh"
#include "detail/scalar_prefix.hh"
#include "detail/scalar_run.hh"
#include "detail/scalar_single.hh"
#include "detail/scalar_words.hh"
#include "detail/unicode_set.hh"

// Optional dynamic Unicode matching. The byte and lightweight UTF-8 headers
// never include the property tables.
namespace rexc::unicode {
namespace impl {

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
    int left = -1;
    if (pos) {
      size_t start = pos - 1;
      while (start && pos - start < 4 && (s[start] & 0xc0) == 0x80) --start;
      left = utf8::impl::scalar(s.substr(0, pos), start);
      if (start != pos) left = -1;
    }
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

struct Plan {
  std::string source;
  detail::Program program;
  Alphabet alphabet;
  std::optional<rexc::Regex> literal;
  std::unique_ptr<detail::Keywords> keywords;
  std::unique_ptr<Interior> interior;
  std::unique_ptr<ScalarMask> mask;
  std::unique_ptr<ScalarChoices> choices;
  std::unique_ptr<detail::OrderedScan> ordered;
  std::unique_ptr<detail::AsciiTags> tags;
  bool anchored = false;
  std::unique_ptr<ScalarChain> chain;
  int pairs = -1;
  detail::Required required;
  std::unique_ptr<detail::TokenDfa> tokens;
  size_t max_width = View::npos;
  ScalarRun run;
  ScalarWords words;
  std::unique_ptr<WordAlternatives> word_alts;
  PaddedKeywords padded;
  std::unique_ptr<ScalarPrefix> prefix;
  std::unique_ptr<ScalarSingle> singles;
  std::unique_ptr<ScalarColumns> columns;
  int last_ascii = -1;
  int excluded = -1;
  bool non_ascii_tail = false;
  detail::Filter pair;
  size_t pair_width = 0;

  // If every scalar at a position uses the same UTF-8 width, its last
  // byte has a fixed offset. A bit shared by all simple case variants
  // can be masked in both SIMD comparisons. Always verify the scalars.
  void select_pair() {
    size_t offset = 0;
    detail::Filter f;
    for (int pc = program.entry; pc; pc = program.code[pc].b) {
      auto& values = alphabet.sets[program.code[pc].a].spans;
      int n = 0, last = -1;
      for (auto range : values) {
        if (range.hi - range.lo > 2) return;
        for (int c = range.lo; c <= range.hi; ++c) {
          int width = 1 + (c >= 128) + (c >= 2048) + (c >= 65536);
          if (n && width != n) return;
          n = width;
          int byte = (n == 1 ? c : 0x80 | (c & 63)) | 32;
          if (last != -1 && byte != last) return;
          last = byte;
        }
      }
      if (!n) return;
      offset += n;
      f.add(last, offset - 1);
      if (f.gap) {
        f.fold = true;
        pair = f;
        pair_width = offset;
      }
    }
  }

  detail::Capture fixed(View s, size_t pos) const {
    if (s.size() - pos < pair_width) return {};
    auto last = s.size() - pair_width;
    while (pos <= last) {
      pos = pair.next(s, pos, last);
      if (pos == View::npos) break;
      auto next = pos;
      int pc = program.entry;
      while (pc && next < s.size() &&
             alphabet.sets[program.code[pc].a].has(utf8::impl::scalar(s, next)))
        pc = program.code[pc].b;
      if (!pc) return s.substr(pos, next - pos);
      ++pos;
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
    }
  }

  detail::Capture suffix(View s, size_t pos) const {
    for (size_t i = pos + program.length - 1; i < s.size(); ++i) {
      if (!non_ascii_tail) {
        i = s.find(char(last_ascii), i);
        if (i == View::npos) break;
      } else if (static_cast<unsigned char>(s[i]) < 128 && s[i] != last_ascii)
        continue;
      size_t end = i;
      if (!alphabet.sets[program.code[1].a].has(utf8::impl::scalar(s, end)))
        continue;
      size_t start = i, pc = 2;
      for (; pc <= program.length && start > pos; ++pc) {
        auto prev = start - 1;
        while (prev > pos && start - prev < 4 && (s[prev] & 0xc0) == 0x80)
          --prev;
        auto k = prev;
        int c = utf8::impl::scalar(s, k);
        if (k != start || !alphabet.sets[program.code[pc].a].has(c)) break;
        start = prev;
      }
      if (pc > program.length) return s.substr(start, end - start);
    }
    return {};
  }

  explicit Plan(View pattern) : source(pattern) {
    // UTF-8 is self-synchronizing. Valid literals never start or end in
    // the middle of a scalar, so a byte matcher preserves their offsets.
    if (!pattern.empty() && utf8::impl::valid(pattern)) {
      bool plain = pattern.find_first_of(R"(\.[]()^$*+?{})") == View::npos;
      if (plain || detail::Dictionary::supported(pattern)) {
        auto r = rexc::compile(pattern);
        if (r) {
          literal = *r;
          return;
        }
      }
    }
    Compiler c{source, true};
    c.parse_tree(&alphabet);
    auto root = c.tree[c.root];
    if (!alphabet.mixed && root.op == detail::Op::repeat && root.b > 0 &&
        root.c >= 32 && c.tree[root.a].op == detail::Op::byte) {
      // A counted scalar needs one predicate and two counters. Keep the
      // same expansion limit and avoid materializing a chain of copies.
      c.check(size_t(2 * root.c - root.b) < Compiler::dynamic_limit,
              "expanded program too large");
      program = std::move(c.p);
      program.min_bytes = root.b;
      run.minimum = root.b;
      run.maximum = root.c;
      run.set = c.tree[root.a].a;
      run.prepare(alphabet.sets[run.set]);
      return;
    }
    c.lower_tree();
    program = std::move(c.p);
    auto build_required = [&] {
      required.build(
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
    if (ScalarSingle::supports(program, alphabet))
      singles = std::make_unique<ScalarSingle>();
    if (c.has_boundary && padded.build(program, alphabet)) return;
    if (c.has_boundary) words.build(program, alphabet);
    if (words.minimum) return;
    if (c.has_boundary && program.names.size() > 1) {
      auto alt = std::make_unique<WordAlternatives>();
      if (alt->build(program, alphabet)) word_alts = std::move(alt);
    }
    if (c.has_boundary && !alphabet.mixed)
      keywords = detail::Keywords::build(program, [&](int id) {
        const auto& set = alphabet.sets[id];
        if (!set.spans.empty() && set.spans.back().hi >= 128)
          return detail::Bits{};
        return set.ascii;
      });
    if (!alphabet.mixed && !program.straight && program.names.size() == 1 &&
        program.run_set < 0 && program.code.size() <= detail::limit) {
      if (program.code[program.entry].op == detail::Op::alt) {
        ScalarChoices candidates;
        if (candidates.collect(program, alphabet, program.entry))
          choices = std::make_unique<ScalarChoices>(std::move(candidates));
      }
      ScalarPrefix candidate;
      if (candidate.build(program, alphabet))
        prefix = std::make_unique<ScalarPrefix>(std::move(candidate));
      Interior scan;
      if (scan.collect(program, alphabet, program.entry))
        interior = std::make_unique<Interior>(std::move(scan));
    }
    analyze(c);
    if (run.set >= 0) {
      auto& set = alphabet.sets[run.set];
      if (!set.spans.empty()) {
        auto lo = set.spans.front().lo;
        auto width = 1 + (lo >= 128) + (lo >= 2048) + (lo >= 65536);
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
    if (!keywords && !alphabet.mixed && program.names.size() > 9 &&
        program.code.size() <= 4096) {
      std::vector<detail::Bits> bytes;
      bytes.reserve(alphabet.sets.size());
      for (auto& x : alphabet.sets) bytes.push_back(x.ascii);
      detail::TokenDfa plan;
      if (plan.build(program, bytes, true))
        tokens = std::make_unique<detail::TokenDfa>(std::move(plan));
    }
    if (!tokens && !keywords && !alphabet.mixed &&
        program.code.size() > detail::limit && !program.straight &&
        program.min_bytes) {
      auto table = std::make_unique<ScalarColumns>();
      if (table->build(program, alphabet)) columns = std::move(table);
    }
    if (!keywords && !alphabet.mixed) build_required();
    if (required.byte == detail::Required::digits)
      pairs = prefix_bound(program, alphabet);
    if (!alphabet.mixed && program.straight && !pair_width && last_ascii < 0 &&
        program.names.size() == 1 && program.length <= 64) {
      auto m = std::make_unique<ScalarMask>();
      if (m->build(
              program, [&](int id) { return alphabet.sets[id].ascii; }, 128))
        mask = std::move(m);
    }
    auto head = program.code[program.entry];
    anchored = head.op == detail::Op::begin && !head.a;
    if (!alphabet.mixed && !keywords && !choices && !mask && !tokens &&
        !interior && (program.names.size() > 1 || anchored)) {
      detail::OrderedScan scan;
      if (scan.build(program, [&](int id) { return alphabet.sets[id].ascii; }))
        ordered = std::make_unique<detail::OrderedScan>(std::move(scan));
    }
    if (ordered && program.names.size() > 9 && program.names.size() <= 16)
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

}  // namespace impl

class Match {
  friend class Regex;
  std::shared_ptr<const impl::Plan> plan;
  std::array<detail::Capture, 9> small{};
  std::string_view subject;
  std::array<unsigned char, 32> offsets{};
  std::size_t single = 0;
  std::vector<detail::Capture> large;

 public:
  // Count participating captures, including the whole match. Empty
  // captures participate, while an untaken branch contributes nothing.
  size_t participating_count() const {
    if (!plan || (!small[0] && large.empty())) return 0;
    if (!subject.empty()) {
      size_t count = 1;
      for (size_t i = 3; i < 32; i += 2) count += offsets[i] != 255;
      return count;
    }
    if (single) return 1 + (single < plan->program.names.size());
    if (!large.empty())
      return std::count_if(large.begin(), large.end(),
                           [](auto& v) { return bool(v); });
    size_t count = 1;
    for (size_t i = 1; i < std::min(small.size(), plan->program.names.size());
         ++i)
      count += small[i].has_value();
    return count;
  }

  detail::Capture operator[](std::size_t i) const {
    if (!plan || i >= plan->program.names.size()) return {};
    if (i && !subject.empty()) {
      auto a = offsets[2 * i], b = offsets[2 * i + 1];
      if (b == 255 || a > b) return {};
      return std::string_view(subject.data() + a, b - a);
    }
    if (single && i) return i == single ? small[0] : detail::Capture{};
    if (large.empty()) return i < small.size() ? small[i] : detail::Capture{};
    return large[i];
  }

  detail::Capture operator[](std::string_view name) const {
    if (!plan) return {};
    return (*this)[detail::lookup(plan->source, plan->program.names, name)];
  }

  explicit operator bool() const { return bool((*this)[0]); }

  std::string_view view() const {
    return (*this)[0].value_or(std::string_view{});
  }
};

class Regex {
  using View = std::string_view;
  using Mode = detail::Mode;
  using Scratch = std::vector<std::size_t>;
  std::shared_ptr<const impl::Plan> plan;

  Match run(View s, Mode mode, std::size_t pos, Scratch& scratch) const {
    Match m;
    if (pos > s.size() || s.size() > plan->max_width ||
        s.size() - pos < plan->program.min_bytes)
      return m;
    if (plan->literal) {
      auto& re = *plan->literal;
      auto hit = mode == Mode::full     ? re.match(s)
                 : mode == Mode::prefix ? re.prefix(s)
                                        : re.search_from(s, pos);
      if (hit) {
        m.plan = plan;
        m.small[0] = hit.view();
      }
      return m;
    }
    const auto& p = plan->program;
    if (p.code.size() == 1 && plan->run.set >= 0 && mode != Mode::search) {
      auto& r = plan->run;
      size_t end = 0, count = 0;
      while (count < r.maximum && end < s.size()) {
        auto next = end;
        if (!plan->alphabet.sets[r.set].has(utf8::impl::scalar(s, next))) break;
        end = next;
        ++count;
      }
      if (count >= r.minimum && (mode != Mode::full || end == s.size())) {
        m.plan = plan;
        m.small[0] = s.substr(0, end);
      }
      return m;
    }
    if (mode == Mode::search && plan->anchored && pos) return m;
    if (plan->chain) {
      if (plan->chain->match(plan->alphabet, s, mode == Mode::full,
                             m.small.data()))
        m.plan = plan;
      return m;
    }
    if (mode == Mode::search && plan->padded.words) {
      if (plan->padded.search(plan->alphabet, s, pos, m.small.data(),
                              [&](size_t i) {
                                impl::Cursor cursor{plan->alphabet};
                                cursor.read(s, i);
                                return cursor.boundary(s, i);
                              }))
        m.plan = plan;
      return m;
    }
    if (mode == Mode::search && plan->prefix) {
      pos = plan->prefix->start(plan->alphabet, s, pos);
      if (pos == View::npos) return m;
    }
    const bool use_pairs =
        mode == Mode::search && plan->pairs >= 0 && s.size() - pos >= 256;
    if (mode == Mode::search && !use_pairs && !plan->required.possible(s, pos))
      return m;
    if (mode == Mode::search && plan->ordered && !use_pairs) {
      if (p.names.size() > m.small.size()) m.large.resize(p.names.size());
      auto out = m.large.empty() ? m.small.data() : m.large.data();
      if (plan->ordered->search<true>(p, s, pos, out)) {
        if (out[0]) m.plan = plan;
        return m;
      }
    }
    if (mode == Mode::search && plan->anchored) mode = Mode::prefix;
    m.plan = plan;
    if (mode == Mode::search && plan->words.minimum) {
      plan->words.each(s, pos, [&](size_t at, size_t len) {
        m.small[0] = s.substr(at, len);
        return true;
      });
      return m;
    }
    if (mode == Mode::search && plan->choices) {
      m.small[0] = plan->choices->search(p, plan->alphabet, s, pos);
      return m;
    }
    if (mode == Mode::search && plan->mask) {
      m.small[0] = plan->mask->search(plan->alphabet, s, pos);
      return m;
    }
    if (mode == Mode::search && plan->tokens) {
      if (plan->tokens->search(p, s, pos, m.small[0], m.single)) return m;
      m.single = 0;
    }
    if (mode == Mode::search && plan->interior) {
      m.small[0] = plan->interior->search(
          plan->alphabet.sets[plan->interior->body], s, pos);
      return m;
    }
    if (mode == Mode::search && plan->keywords) {
      m.small[0] = plan->keywords->search(s, pos, m.single, [&](size_t i) {
        impl::Cursor cursor{plan->alphabet};
        cursor.read(s, i);
        return cursor.boundary(s, i);
      });
      return m;
    }
    if (mode == Mode::search && plan->pair_width) {
      m.small[0] = plan->fixed(s, pos);
      return m;
    }
    if (mode == Mode::search && (plan->run.set >= 0 || plan->last_ascii >= 0)) {
      m.small[0] = plan->run.set >= 0
                       ? plan->run.search(plan->alphabet.sets[plan->run.set], s,
                                          pos, m.single)
                       : plan->suffix(s, pos);
      return m;
    }
    if (p.names.size() > m.small.size()) m.large.resize(p.names.size());
    auto out = m.large.empty() ? m.small.data() : m.large.data();
    if (plan->alphabet.mixed)
      detail::LargePlan::threads(p, s, mode, pos, out, scratch,
                                 impl::MixedCursor{{plan->alphabet}});
    else if (use_pairs)
      detail::LargePlan::threads(
          p, s, mode, pos, out, scratch,
          impl::DigitCursor{{plan->alphabet}, plan->pairs});
    else
      detail::LargePlan::threads(p, s, mode, pos, out, scratch,
                                 impl::Cursor{plan->alphabet});
    return m;
  }

 public:
  explicit Regex(View pattern) : plan(std::make_shared<impl::Plan>(pattern)) {}

  std::size_t capture_count() const { return plan->program.names.size() - 1; }

  Match match(View s) const {
    Scratch scratch;
    return run(s, Mode::full, 0, scratch);
  }

  bool test(View s) const { return bool(match(s)); }

  bool operator()(View s) const { return test(s); }

  Match prefix(View s) const {
    Scratch scratch;
    return run(s, Mode::prefix, 0, scratch);
  }

  Match search_from(View s, std::size_t pos) const {
    Scratch scratch;
    if (plan->ordered && !plan->ordered->possible(s)) return {};
    return run(s, Mode::search,
               plan->alphabet.mixed ? pos : utf8::impl::boundary(s, pos),
               scratch);
  }

  size_t count_matching_lines(View s) const {
    if (plan->words.minimum)
      return detail::word_lines(
          s, [&](auto emit) { plan->words.each(s, 0, emit); });
    return detail::matching_lines(s, *this, plan->required);
  }

  bool contains(View s) const {
    if (s.size() < plan->program.min_bytes ||
        (plan->ordered && !plan->ordered->possible(s)) ||
        !plan->required.possible(s, 0))
      return false;
    if (plan->words.minimum) {
      bool found = false;
      plan->words.each(s, 0, [&](size_t, size_t) { return found = true; });
      return found;
    }
    Scratch scratch;
    return bool(run(s, Mode::search,
                    plan->alphabet.mixed ? 0 : utf8::impl::boundary(s, 0),
                    scratch));
  }

  Match search(View s) const {
    if (plan->ordered && !plan->ordered->possible(s)) return {};
    Scratch scratch;
    return run(s, Mode::search,
               plan->alphabet.mixed ? 0 : utf8::impl::boundary(s, 0), scratch);
  }
  struct Range;
  Range find_all(View s) const;
  template <class F>
  void for_each_span(View s, F emit) const;
  template <class F>
  void for_each_match(View s, F emit) const;
};

struct Regex::Range {
  Regex re;
  View input;

  struct Iterator {
    using value_type = Match;
    using difference_type = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;
    const Range* range;
    Scratch scratch;
    Match current;

    explicit Iterator(const Range* r)
        : range(r), current(r->re.run(r->input, Mode::search, 0, scratch)) {}

    const Match& operator*() const { return current; }

    bool operator==(std::default_sentinel_t) const { return !current; }

    Iterator& operator++() {
      auto s = range->input, v = current.view();
      auto end = s.empty() ? 0 : std::size_t(v.data() - s.data()) + v.size();
      if (v.empty() && end == s.size())
        current = {};
      else
        current = range->re.run(s, Mode::search,
                                range->re.plan->alphabet.mixed
                                    ? end + v.empty()
                                    : utf8::impl::boundary(s, end + v.empty()),
                                scratch);
      return *this;
    }

    void operator++(int) { ++*this; }
  };

  Iterator begin() const { return Iterator(this); }

  std::default_sentinel_t end() const { return {}; }
};

inline Regex::Range Regex::find_all(View input) const { return {*this, input}; }

template <class F>
inline void Regex::for_each_match(View s, F emit) const {
  if (plan->chain) {
    if (plan->chain->rejects_prefix(s) || !plan->required.possible(s, 0)) return;
    Match m;
    if (s.size() >= plan->program.min_bytes && !utf8::impl::boundary(s, 0) &&
        plan->chain->match(plan->alphabet, s, false, m.small.data())) {
      m.plan = plan;
      emit(static_cast<const Match&>(m));
    }
    return;
  }
  if (plan->word_alts) {
    Match m;
    m.plan = plan;
    m.plan->word_alts->each(m.plan->alphabet, s, [&](View hit, size_t group) {
      m.small[0] = hit;
      m.single = group;
      emit(static_cast<const Match&>(m));
    });
    return;
  }
  if ((plan->ordered && !plan->ordered->possible(s)) ||
      s.size() < plan->program.min_bytes || !plan->required.possible(s, 0))
    return;
  if (plan->anchored) {
    if (auto m = search(s)) emit(m);
    return;
  }
  if (plan->ordered && (plan->pairs < 0 || s.size() < 256)) {
    auto self = *this;
    Match m;
    m.plan = self.plan;
    size_t pos = utf8::impl::boundary(s, 0);
    auto tags = m.plan->tags.get();
    if (tags && tags->eligible(s) &&
        tags->prepare(m.plan->program, *m.plan->ordered)) {
      m.subject = s;
      auto& hit = m.small[0];
      while (tags->search(m.plan->program, s, pos, hit, m.offsets.data())) {
        if (!hit) return;
        emit(static_cast<const Match&>(m));
        pos = size_t(hit->data() - s.data()) + hit->size();
        hit.reset();
      }
      m.subject = {};
    }
    if (m.plan->program.names.size() > m.small.size())
      m.large.resize(m.plan->program.names.size());
    auto out = m.large.empty() ? m.small.data() : m.large.data();
    for (;;) {
      if (!m.plan->ordered->search<true>(m.plan->program, s, pos, out)) {
        Scratch scratch;
        while (pos < s.size()) {
          auto next = self.run(s, Mode::search, pos, scratch);
          if (!next) break;
          emit(static_cast<const Match&>(next));
          pos = size_t(next.view().data() - s.data()) + next.view().size();
        }
        return;
      }
      if (!out[0]) return;
      emit(static_cast<const Match&>(m));
      pos = size_t(out[0]->data() - s.data()) + out[0]->size();
      out[0].reset();
    }
  }
  for (const auto& m : find_all(s)) emit(m);
}

template <class F>
inline void Regex::for_each_span(View s, F emit) const {
  if (s.size() > plan->max_width || s.size() < plan->program.min_bytes) return;
  auto owner = plan;
  const auto& run = owner->run;
  if (owner->literal) {
    owner->literal->for_each_span(s, emit);
  } else if (owner->words.minimum) {
    owner->words.each(s, 0, [&](size_t at, size_t len) {
      emit(s.substr(at, len));
      return false;
    });
  } else if (owner->singles && s.size() >= 4096) {
    auto self = *this;
    Scratch scratch;
    auto pos = owner->singles->each(
        owner->program, owner->alphabet, s, emit, [&](size_t i) {
          return i + self.run(s, Mode::search, i, scratch).view().size();
        });
    while (pos < s.size()) {
      auto m = self.run(s, Mode::search, pos, scratch);
      if (!m) break;
      emit(m.view());
      pos = size_t(m.view().data() - s.data()) + m.view().size();
    }
  } else if (owner->columns) {
    auto self = *this;
    auto pos = owner->columns->each(s, emit);
    Scratch scratch;
    while (pos < s.size()) {
      auto hit = self.run(s, Mode::search, pos, scratch);
      if (!hit) break;
      auto view = hit.view();
      emit(view);
      pos = size_t(view.data() - s.data()) + view.size();
    }
  } else if (owner->excluded >= 0 && impl::valid_text(s)) {
    // A greedy run excludes a single ASCII delimiter. Include the empty
    // match at its end, just as find_all does.
    for (size_t pos = 0;;) {
      auto end = std::min(s.size(), s.find(char(owner->excluded), pos));
      emit(s.substr(pos, end - pos));
      if (end != pos) emit(s.substr(end, 0));
      if (end == s.size()) break;
      pos = end + 1;
    }
  } else if (run.set >= 0 && run.minimum == 1 && run.maximum == 1) {
    run.each_scalar(owner->alphabet.sets[run.set], s, emit);
  } else if (run.set >= 0 && run.minimum) {
    size_t group = 0, pos = 0;
    while (pos < s.size()) {
      auto hit = run.search(owner->alphabet.sets[run.set], s, pos, group);
      if (!hit) break;
      emit(*hit);
      pos = size_t(hit->data() - s.data()) + hit->size();
    }
  } else {
    for (const auto& m : find_all(s)) emit(m.view());
  }
}

struct Result {
  std::optional<Regex> value;
  Error failure{};

  explicit operator bool() const { return value.has_value(); }

  const Regex& operator*() const { return value.value(); }

  const Regex* operator->() const { return &value.value(); }

  Error error() const { return failure; }
};

[[nodiscard]] inline Result compile(std::string_view pattern) {
  try {
    return {Regex(pattern), {}};
  } catch (Error e) {
    return {{}, e};
  }
}

}  // namespace rexc::unicode

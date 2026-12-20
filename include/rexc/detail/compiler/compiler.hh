#pragma once
#include <algorithm>
#include <bit>
#include <optional>
#include <utility>

#include "../engine/history.hh"
#include "program.hh"

namespace rexc::detail {

struct Compiler {
  static constexpr size_t state_limit = 512;

  static constexpr size_t dynamic_limit = program_limit;
  static constexpr size_t dynamic_states = 2048;
  View pattern;
  bool dynamic = false;
  static constexpr size_t static_limit = 2048;
  bool wide_static = false;

  constexpr size_t instruction_limit() const {
    return dynamic ? dynamic_limit : wide_static ? static_limit : limit;
  }

  size_t pos = 0;
  Program p{};
  std::vector<Node> tree{};

  constexpr int peek() const {
    return pos == pattern.size() ? -1 : static_cast<unsigned char>(pattern[pos]);
  }

  constexpr bool take(int c) {
    if (peek() != c) return false;
    ++pos;
    return true;
  }

  constexpr void check(bool ok, View why) const {
    if (!ok) throw Error{pos, why};
  }

  constexpr int node(Node n) {
    check(
        tree.size() < (dynamic || wide_static ? 2 * instruction_limit() : limit),
        "pattern too complex");
    tree.push_back(n);
    return int(tree.size()) - 1;
  }

  constexpr int number() {
    check(digit(peek()), "expected repetition count");
    int n = 0;
    while (digit(peek())) {
      n = n * 10 + peek() - '0';
      check(n <= int(instruction_limit()), "repetition too large");
      ++pos;
    }
    return n;
  }

  // Return -1 for a set-valued escape.
  constexpr int character(Bits& out) {
    check(peek() != -1, "expected character");
    if (!take('\\')) return static_cast<unsigned char>(pattern[pos++]);
    int c = peek();
    check(c >= 0, "trailing escape");
    ++pos;
    if (c == 'b') return '\b';  // Backspace inside a bracket expression.
    if (c == 'f') return '\f';
    if (c == 'v') return '\v';
    if (c == 'a') return '\a';
    if (c == 'n') return '\n';
    if (c == 'r') return '\r';
    if (c == 't') return '\t';
    if (c == '0') return 0;
    if (c == 'x') {
      int value = 0;
      for (int i = 0; i < 2; ++i) {
        int h = peek();
        if (h >= 'A' && h <= 'F') h += 'a' - 'A';
        check(digit(h) || (h >= 'a' && h <= 'f'), "expected hexadecimal digit");
        value = value * 16 + (digit(h) ? h - '0' : h - 'a' + 10);
        ++pos;
      }
      return value;
    }
    if (!letter(c) && !digit(c)) return c;
    check(c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S',
          "unsupported escape");
    Bits b;
    if (c == 's' || c == 'S') {
      b.range(9, 13);
      b.set(' ');
    } else {
      b.range('0', '9');
      if (c == 'w' || c == 'W') {
        b.range('a', 'z');
        b.range('A', 'Z');
        b.set('_');
      }
    }
    if (c < 'a') b.invert();
    for (int i = 0; i < 4; ++i) out.words[i] |= b.words[i];
    return -1;
  }

  constexpr int open_group() {
    bool capture = true;
    Name name;
    if (take('?')) {
      if (take(':'))
        capture = false;
      else {
        take('P');
        check(take('<') && letter(peek()), "expected group name");
        name.offset = pos;
        while (letter(peek()) || digit(peek())) ++pos;
        name.length = pos - name.offset;
        check(take('>'), "expected >");
        for (size_t i = 1; i < p.names.size(); ++i) {
          auto n = p.names[i];
          check(pattern.substr(n.offset, n.length) !=
                    pattern.substr(name.offset, name.length),
                "duplicate name");
        }
      }
    }
    int id = int(p.names.size());
    if (capture) {
      check(size_t(id) <
                (dynamic || wide_static ? Names::capacity : Names::compact),
            "too many captures");
      p.names.push_back(name);
    }
    return capture ? id : 0;
  }

  bool insensitive = false, dot_all = false, multiline = false;
  bool extended = false, line_anchors = false;

  constexpr bool flags(char terminator) {
    if (peek() != '?') return false;
    auto i = pos + 1;
    while (i < pattern.size() && View("ismx").find(pattern[i]) != View::npos)
      ++i;
    if (i == pos + 1 || i == pattern.size() || pattern[i] != terminator)
      return false;
    for (++pos; pos < i; ++pos) {
      if (pattern[pos] == 'i') insensitive = true;
      if (pattern[pos] == 's') dot_all = true;
      if (pattern[pos] == 'x') extended = true;
      if (pattern[pos] == 'm') {
        check(dynamic || wide_static, "multiline requires dynamic compilation");
        multiline = true;
      }
    }
    ++pos;
    return true;
  }

  constexpr void fold(Bits& b) const {
    if (!insensitive) return;
    // ASCII upper and lower case occupy corresponding bits of word 1.
    auto letters = (b.words[1] | (b.words[1] >> 32)) & 0x07fffffeu;
    b.words[1] |= letters | (letters << 32);
  }

  constexpr void named_class(Bits& b) {
    pos += 2;
    size_t start = pos;
    while (letter(peek())) ++pos;
    auto name = pattern.substr(start, pos - start);
    check(take(':') && take(']'), "invalid named class");
    if (name == "upper")
      b.range('A', 'Z');
    else if (name == "lower")
      b.range('a', 'z');
    else if (name == "digit")
      b.range('0', '9');
    else if (name == "alpha" || name == "alnum") {
      b.range('A', 'Z');
      b.range('a', 'z');
      if (name == "alnum") b.range('0', '9');
    } else if (name == "space") {
      b.range(9, 13);
      b.set(' ');
    } else
      check(false, "unsupported named class");
  }

  constexpr Bits byte_set() {
    Bits b;
    if (take('[')) {
      bool neg = take('^');
      if (take(']')) b.set(']');
      while (!take(']')) {
        if (peek() == '[' && pattern.substr(pos, 2) == "[:") {
          named_class(b);
          continue;
        }
        int lo = character(b);
        if (peek() == '-' && pos + 1 < pattern.size() &&
            pattern[pos + 1] != ']') {
          ++pos;
          int hi = character(b);
          check(lo >= 0 && hi >= lo, "invalid range");
          b.range(lo, hi);
        } else if (lo >= 0)
          b.set(lo);
      }
      fold(b);
      if (neg) b.invert();
    } else if (take('.')) {
      if (!dot_all) b.set('\n');
      b.invert();
    } else {
      check(View("*+?{}").find(char(peek())) == View::npos,
            "unexpected quantifier");
      int c = character(b);
      if (c >= 0) b.set(c);
      fold(b);
    }
    return b;
  }

  // Unescaped bytes outside classes have the same spelling in both
  // front ends. Keep metacharacters and quantifier binding in the parser.
  static constexpr auto ordinary = [] {
    std::array<bool, 256> table;
    table.fill(true);
    for (unsigned char c : View(R"(\.[]()|^$*+?{})")) table[c] = false;
    return table;
  }();

  bool has_boundary = false, has_anchor = false;

  template <class Alphabet>
  constexpr int atom(Alphabet alphabet) {
    if (pattern.substr(pos, 2) == R"(\b)") {
      pos += 2;
      has_boundary = true;
      return node({Op::boundary});
    }
    if (take('(')) {
      if constexpr (!std::is_same_v<Alphabet, std::nullptr_t>) {
        if (pattern.substr(pos, 4) == "?-u:") {
          pos += 4;
          int id = alphabet->raw_class(*this);
          check(take(')'), "expected one raw byte class");
          return node({Op::byte, id});
        }
      }
      bool saved = insensitive, dot = dot_all, lines = multiline,
           space = extended;
      int id = flags(':') ? 0 : open_group();
      int child = expression(alphabet);
      check(take(')'), "expected )");
      insensitive = saved;
      dot_all = dot;
      multiline = lines;
      extended = space;
      if constexpr (std::is_same_v<Alphabet, std::nullptr_t>) {
        // Preserve repeated groups for the DFA's suffix and loop analysis.
        if (dynamic && tree[child].op == Op::alt &&
            View("*+?{").find(char(peek())) == View::npos)
          child = byte_choice(child);
      }
      return id ? node({Op::group, child, id}) : child;
    }
    if (peek() == '^' || peek() == '$') {
      has_anchor = true;
      line_anchors |= multiline;
      return node({pattern[pos++] == '^' ? Op::begin : Op::end, int(multiline)});
    }
    if constexpr (!std::is_same_v<Alphabet, std::nullptr_t>)
      return node({Op::byte, (*alphabet)(*this)});
    // Keep raw runs as one syntax node. A following quantifier binds
    // only the final byte, which must be parsed as a separate atom.
    if (!extended && (dynamic || (pattern.size() >= 128 && !insensitive))) {
      auto end = pos;
      while (end < pattern.size() &&
             ordinary[static_cast<unsigned char>(pattern[end])])
        ++end;
      if (end > pos && end < pattern.size() &&
          View("*+?{").find(pattern[end]) != View::npos)
        --end;
      if (end - pos >= 2) {
        check(end <= 0x7fffffff, "literal offset too large");
        auto begin = pos;
        pos = end;
        return node({Op::literal, int(begin), int(end), int(insensitive)});
      }
    }
    return byte_node(byte_set());
  }

  // Only untagged single-byte alternatives can share one predicate.
  constexpr int byte_choice(int root_id) {
    Bits merged;
    for (int i = root_id;; i = tree[i].a) {
      bool split = tree[i].op == Op::alt;
      auto arm = tree[split ? tree[i].b : i];
      if (arm.op != Op::byte) return root_id;
      for (int j = 0; j < 4; ++j) merged.words[j] |= p.sets[arm.a].words[j];
      if (!split) return byte_node(merged);
    }
  }

  // Each predicate is interned once. Repeated byte classes and expanded
  // groups reuse their slot. Always check all bits before accepting a hit.
  struct SetCache {
    std::uint16_t ids[256]{};
  };

  SetCache* cache = nullptr;

  constexpr int intern_set(Bits b) {
    std::uint16_t* slot = nullptr;
    if (cache) {
      auto hash = b.words[0] ^ std::rotl(b.words[1], 13) ^
                  std::rotl(b.words[2], 31) ^ std::rotl(b.words[3], 47);
      auto index = (hash * 0x9e3779b97f4a7c15ULL) >> 56;
      // The cache is present from the first insertion and never erases
      // slots. An empty slot therefore proves the predicate is new.
      // Bound collision probes and retain the exact linear fallback.
      for (unsigned j = 0; j < 4; ++j) {
        slot = &cache->ids[(index + j) & 255];
        if (!*slot) {
          p.sets.push_back(b);
          *slot = std::uint16_t(p.sets.size());
          return int(p.sets.size()) - 1;
        }
        if (p.sets[*slot - 1] == b) return *slot - 1;
      }
    }
    int i = 0;
    while (i < int(p.sets.size()) && p.sets[i] != b) ++i;
    if (i == int(p.sets.size())) p.sets.push_back(b);
    return i;
  }

  constexpr int byte_node(Bits b) { return node({Op::byte, intern_set(b)}); }

  // Nested groups share a stack of node IDs. Each group owns a suffix
  // of completed alternatives followed by its current concatenation.
  std::vector<int> pending{};

  constexpr int join(Op op, size_t start) {
    if (start == pending.size()) return 0;
    auto* ids = pending.data() + start;
    for (size_t n = pending.size() - start; n > 1; n = (n + 1) / 2) {
      for (size_t i = 0; i < n; i += 2)
        ids[i / 2] = i + 1 < n ? node({op, ids[i], ids[i + 1]}) : ids[i];
    }
    int result = ids[0];
    pending.resize(start);
    return result;
  }

  template <class Alphabet = std::nullptr_t>
  constexpr int expression(Alphabet alphabet = nullptr) {
    check(++nesting <= 64, "nesting too deep");
    int result = -1;
    bool balance = (dynamic || wide_static) && pattern.size() > 512;
    size_t branches = pending.size();
    do {
      size_t terms = pending.size();
      int seq = 0;
      while (peek() != -1 && peek() != ')' && peek() != '|') {
        if (extended && View(" \t\r\n\f\v#").find(pattern[pos]) != View::npos) {
          if (take('#'))
            while (peek() != -1 && peek() != '\n') ++pos;
          else
            ++pos;
          continue;
        }
        if (peek() == '(') {
          ++pos;
          if (flags(')')) continue;
          --pos;
        }
        int x = atom(alphabet), lo = 0, hi = -1;
        bool repeat = true;
        if (take('+'))
          lo = 1;
        else if (take('?'))
          hi = 1;
        else if (take('{')) {
          lo = number();
          hi = take(',') ? (digit(peek()) ? number() : -1) : lo;
          check((hi < 0 || hi >= lo) && take('}'), "invalid repetition");
        } else
          repeat = take('*');
        if (repeat) {
          check(tree[x].op != Op::begin && tree[x].op != Op::end &&
                    tree[x].op != Op::boundary,
                "quantified anchor");
          x = node({take('?') ? Op::lazy_repeat : Op::repeat, x, lo, hi});
        }
        if (balance)
          pending.push_back(x);
        else
          seq = seq ? node({Op::seq, seq, x}) : x;
      }
      if (balance) {
        pending.push_back(join(Op::seq, terms));
      } else
        result = result < 0 ? seq : node({Op::alt, result, seq});
    } while (take('|'));
    --nesting;
    if (balance) result = join(Op::alt, branches);
    if constexpr (requires { alphabet->unite_all(tree, result); }) {
      if (tree[result].op == Op::alt) {
        int id = alphabet->unite_all(tree, result);
        if (id >= 0) return node({Op::byte, id});
      }
    }
    return result;
  }

  int nesting = 0, root = 0;
  size_t empty_after = 0;

  constexpr int emit(Node n) {
    if (n.op == Op::save)
      check(valid_tag(n.a, p.names.size()), "invalid capture slot");
    check(p.code.size() < (instruction_limit()), "expanded program too large");
    if (n.op == Op::alt || n.op == Op::lazy || n.op == Op::boundary ||
        ((n.op == Op::begin || n.op == Op::end) && n.a))
      p.straight = false;
    if (n.op == Op::byte) ++p.length;
    p.code.push_back(n);
    return int(p.code.size()) - 1;
  }

  constexpr bool nullable(int id) const {
    auto n = tree[id];
    switch (n.op) {
      case Op::seq:
        return nullable(n.a) && nullable(n.b);
      case Op::alt:
        return nullable(n.a) || nullable(n.b);
      case Op::group:
        return nullable(n.a);
      case Op::lazy_repeat:
      case Op::repeat:
        return !n.b || nullable(n.a);
      default:
        return n.op != Op::byte && n.op != Op::literal;
    }
  }

  int budget = dynamic ? 65536 : 4096;

  // A bounded predicate emits one byte per copy and an extra split for
  // each optional copy. Counter plans must enforce the same program limit.
  static constexpr size_t repeat_cost(Node repeat) {
    return size_t(2 * repeat.c - repeat.b);
  }

  struct CountedRepeat {
    int set;
    size_t minimum, maximum;
    bool whole;
  };

  constexpr std::optional<CountedRepeat> counted_repeat(int threshold) const {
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
    check(repeat_cost(n) + (whole ? 2 : 0) < instruction_limit(),
          "expanded program too large");
    return CountedRepeat{tree[n.a].a, size_t(n.b), size_t(n.c), whole};
  }

  // Every edge out of a lowered subtree points to its continuation.
  // Lower the first copy once and rebase its local edges for each copy.
  // Predicate IDs, assertions and capture slots are shared, never rebased.
  constexpr int lower_copies(Node n, Op split, int exit) {
    const int base = int(p.code.size()), remaining = budget;
    const size_t before = p.length;
    const int entry = lower(n.a, exit);
    const int width = int(p.code.size()) - base;
    const int optional = n.c - n.b;
    const size_t total = size_t(base) + size_t(width) * n.c + optional;
    check(total <= instruction_limit(), "expanded program too large");
    auto extra = size_t(remaining - budget) * (n.c - 1);
    check(extra < size_t(budget), "expansion limit exceeded");
    budget -= int(extra);
    p.length += (p.length - before) * (n.c - 1);
    if (optional) p.straight = false;
    const bool shared = split == Op::alt && optional > 32 && !nullable(n.a);
    if (total > p.code.capacity())
      p.code.reserve(std::max(total, p.code.capacity() * 2));
    int next = entry;
    if (optional) {
      next = int(p.code.size());
      p.code.push_back({split, entry, exit});
    }
    for (int i = 1; i < n.c; ++i) {
      const int delta = int(p.code.size()) - base;
      auto link = [&](int pc) { return pc == exit ? next : pc + delta; };
      for (int j = 0; j < width; ++j) {
        auto ins = p.code[base + j];
        ins.b = link(ins.b);
        if (ins.op == Op::alt || ins.op == Op::lazy) ins.a = link(ins.a);
        p.code.push_back(ins);
      }
      int body = link(entry);
      if (i < optional) {
        p.code.push_back({split, body, shared ? exit : next});
        next = int(p.code.size()) - 1;
      } else {
        next = body;
      }
    }
    return next;
  }

  constexpr int lower(int id, int next) {
    check(--budget > 0, "expansion limit exceeded");
    auto n = tree[id];
    switch (n.op) {
      case Op::empty:
        return next;
      case Op::literal:
        for (int j = n.b; j > n.a;) {
          Bits b;
          unsigned char c = pattern[--j];
          b.set(c);
          // The active flags may have changed since parsing this run.
          if (n.c && unsigned((c | 32) - 'a') < 26) b.set(c ^ 32);
          next = emit({Op::byte, intern_set(b), next});
        }
        return next;
      case Op::seq:
        return lower(n.a, lower(n.b, next));
      case Op::alt:
        return emit({Op::alt, lower(n.a, next), lower(n.b, next)});
      case Op::group: {
        int end = emit({Op::save, 2 * n.b + 1, next});
        return emit({Op::save, 2 * n.b, lower(n.a, end)});
      }
      case Op::lazy_repeat:
      case Op::repeat: {
        // Keep the exit on edge b so greedy scanners cannot follow a cycle.
        auto split = n.op == Op::lazy_repeat ? Op::lazy : Op::alt;
        // Emit the loop once. The mandatory prefix of an unbounded
        // class repeat then uses the same reservation as an exact count.
        if (dynamic && n.c < 0 && n.b > 1 && tree[n.a].op == Op::byte) {
          int loop = emit({split, 0, next});
          int body = lower(n.a, loop);
          p.code[loop].a = body;
          next = loop;
          n.c = n.b;
        }
        if ((dynamic ? n.c >= 1 : wide_static && n.c >= 16) &&
            tree[n.a].op == Op::byte) {
          auto count = repeat_cost(n);
          check(count < instruction_limit() &&
                    p.code.size() <= instruction_limit() - count,
                "expanded program too large");
          budget -= n.c;
          check(budget > 0, "expansion limit exceeded");
          if (p.code.size() + count > p.code.capacity())
            p.code.reserve(
                std::max(p.code.size() + count, p.code.capacity() * 2));
          int exit = next;
          auto id = tree[n.a].a;
          bool shared = split == Op::alt && n.c - n.b > 32;
          // The expansion and instruction budgets were checked above.
          // Account for the uniform run once instead of per instruction.
          p.length += n.c;
          if (n.b != n.c) p.straight = false;
          for (int i = n.b; i < n.c; ++i) {
            int body = int(p.code.size());
            p.code.push_back({Op::byte, id, next});
            p.code.push_back({split, body, shared ? exit : next});
            next = body + 1;
          }
          for (int i = 0; i < n.b; ++i) {
            p.code.push_back({Op::byte, id, next});
            next = int(p.code.size()) - 1;
          }
          return next;
        }
        if (dynamic && n.c >= 8) return lower_copies(n, split, next);
        if (n.c < 0) {
          int loop = emit({split, 0, next});
          int child = lower(n.a, loop);
          p.code[loop].a = child;
          // Split the initial choice from the loop back-edge for a
          // nullable star. Its first empty capture must outrank skipping it.
          next = !n.b && nullable(n.a) ? emit({split, child, next}) : loop;
        } else {
          // Once a greedy optional copy is skipped, trying identical later
          // copies only repeats shorter paths already explored. Give every
          // split the same exit so wide bounds do not seed dozens of threads.
          int exit = next;
          bool shared = (dynamic || wide_static) && split == Op::alt &&
                        n.c - n.b > 32 && !nullable(n.a);
          for (int i = n.b; i < n.c; ++i)
            next = emit({split, lower(n.a, next), shared ? exit : next});
        }
        for (int i = 0; i < n.b; ++i) next = lower(n.a, next);
        return next;
      }
      default:
        return emit({n.op, n.a, next});
    }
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

  template <class F>
  static constexpr void for_each(Bits bits, F fn) {
    for (int i = 0; i < 4; ++i) {
      auto w = bits.words[i];
      while (w) {
        fn(i * 64 + std::countr_zero(w));
        w &= w - 1;
      }
    }
  }

  struct DfaOverflow {};

  // State zero carries begin-of-input context. Never intern it as an
  // ordinary destination, even if its raw PCs and left context recur.
  static constexpr size_t state_hash(const Bits& raw, bool left) {
    auto x = raw.words[0] ^ std::rotl(raw.words[1], 13) ^
             std::rotl(raw.words[2], 31) ^ std::rotl(raw.words[3], 47);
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
    for_each(boundaries, [&](int c) {
      check(size_t(p.width) < std::size(reps), "DFA class limit exceeded");
      reps[p.width++] = c;
    });
    for (int i = 0; i < p.width; ++i) {
      int end = i + 1 == p.width ? 256 : reps[i + 1];
      std::fill(p.classes.begin() + reps[i], p.classes.begin() + end,
                static_cast<unsigned char>(i));
    }
    return boundaries;
  }

  constexpr void determinize(auto emit_edge) {
    int reps[256];
    auto boundaries = classify(reps);
    auto estimate = p.length + 2;
    p.rows.reserve(estimate);
    if (!std::is_constant_evaluated()) p.edges.reserve(estimate * p.width);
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
    std::vector<Bits> states;
    states.reserve(estimate);
    // intern() writes the context before a new state can be read.
    std::array<bool, dynamic_states> previous;
    previous[0] = false;
    Bits first;
    first.set(p.entry);
    states.push_back(first);
    static_assert(dynamic_states <= UINT16_MAX && state_limit <= dynamic_states);
    // Keep small patterns allocation-free here. Double at half capacity.
    // Compare the full key on collisions and bound hostile probe chains.
    std::uint16_t small[256]{};
    std::vector<std::uint16_t> table;
    auto index = small;
    size_t capacity = std::size(small);
    auto find = [&](const Bits& raw, bool left) {
      auto slot = state_hash(raw, left) & (capacity - 1);
      for (size_t probes = 0;; ++probes) {
        auto id = index[slot];
        if (!id || (states[id] == raw && previous[id] == left)) return slot;
        if (dynamic && probes >= 63) throw DfaOverflow{};
        slot = (slot + 1) & (capacity - 1);
      }
    };
    bool overflow = false;
    auto intern = [&](const Bits& raw, bool left) {
      auto slot = find(raw, left);
      if (index[slot]) return int(index[slot]);
      auto id = states.size();
      if (dynamic && id >= dynamic_states) throw DfaOverflow{};
      if (wide_static && !dynamic && id >= state_limit) {
        overflow = true;
        return 0;
      }
      check(dynamic || id < state_limit, "DFA state limit exceeded");
      if (id > capacity / 2) {
        capacity *= 2;
        table.assign(capacity, 0);
        index = table.data();
        for (size_t j = 1; j < id; ++j)
          index[find(states[j], previous[j])] = static_cast<std::uint16_t>(j);
        slot = find(raw, left);
      }
      previous[id] = left;
      states.push_back(raw);
      index[slot] = static_cast<std::uint16_t>(id);
      return int(id);
    };
    // Lowering emits most consuming instructions immediately after their
    // successor. Intersect a row with each column and shift all such PCs
    // together. Only jumps to non-adjacent successors need a scatter.
    std::uint64_t columns[256];
    std::uint64_t jumps = 0;
    bool words[256];
    const bool packed = dynamic && p.code.size() <= 64;
    if (packed) {
      std::fill_n(columns, p.width, 0);
      if (has_boundary)
        for (int k = 0; k < p.width; ++k) words[k] = word(reps[k]);
      for (size_t j = 1; j < p.code.size(); ++j) {
        auto n = p.code[j];
        if (n.op != Op::byte) continue;
        auto bit = std::uint64_t{1} << j;
        if (n.b != int(j) - 1) jumps |= bit;
        auto mask = p.sets[n.a];
        for (int w = 0; w < 4; ++w) mask.words[w] &= boundaries.words[w];
        for_each(mask, [&](int c) { columns[p.classes[c]] |= bit; });
      }
    }
    std::vector<Bits> targets;
    if (!has_boundary && (std::is_constant_evaluated() || (dynamic && !packed)))
      targets.resize(p.width);
    int dead[2]{};
    size_t work = 0;
    for (size_t i = 0; !overflow && i < states.size(); ++i) {
      // Leave constexpr budget for freezing and matching. Branch-heavy
      // graphs can exhaust it well before reaching the DFA row limit.
      if (wide_static) {
        work += p.width;
        for (auto w : states[i].words) work += 4 * std::popcount(w);
        if (work > 4800) {
          overflow = true;
          break;
        }
      }
      Bits active, crossing, final;
      for_each(states[i], [&](int j) {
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
          std::uint64_t last[2]{};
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
                raw.set(p.code[std::countr_zero(w)].b);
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
        if (i) std::fill(targets.begin(), targets.end(), Bits{});
        for_each(active, [&](int j) {
          auto n = p.code[j];
          if (n.op != Op::byte) return;
          auto mask = p.sets[n.a];
          for (int w = 0; w < 4; ++w) mask.words[w] &= boundaries.words[w];
          for_each(mask, [&](int c) { targets[p.classes[c]].set(n.b); });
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
        for_each(previous[i] != right ? crossing : active, [&](int j) {
          auto n = p.code[j];
          if (n.op == Op::byte && p.sets[n.a].has(c)) raw.set(n.b);
        });
        emit_edge(intern(raw, right));
      }
    }
    if (overflow) p.rows.clear();
  }

  template <class Alphabet = std::nullptr_t>
  [[gnu::always_inline]] constexpr void parse_tree(Alphabet alphabet = nullptr) {
    auto bound = std::min<size_t>(limit, pattern.size());
    // Size both dynamic buffers from the input as well as the inline
    // DFA budget. A long class or a large repeat can still skew either
    // estimate, so keep the initial reservation bounded.
    auto initial = dynamic ? std::min(pattern.size(), dynamic_limit) : bound;
    tree.reserve(std::max(initial, std::min<size_t>(limit, 2 * bound + 1)));
    if constexpr (requires { alphabet->sets.reserve(bound); })
      alphabet->sets.reserve(std::min<size_t>(bound, 8));
    else
      p.sets.reserve(std::min<size_t>(bound, 32));
    p.code.reserve(std::max(initial, std::min<size_t>(limit, bound + 2)));
    tree.push_back({Op::empty});
    p.code.push_back({Op::accept});
    root = expression(alphabet);
    check(pos == pattern.size(), "unexpected )");
  }

  template <class Alphabet = std::nullptr_t>
  [[gnu::always_inline]] constexpr void parse(Alphabet alphabet = nullptr) {
    parse_tree(alphabet);
    lower_tree();
  }

  constexpr void lower_tree() {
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
    if (p.code.size() > 1) {
      // A wide counted repeat may expand a tiny tree into thousands of
      // instructions. Compute its lower bound on the original tree instead.
      auto entry = p.code[p.entry];
      bool empty_exit = entry.op == Op::alt && !entry.b && entry.a < p.entry;
      if (p.code.size() > limit && tree.size() <= limit &&
          (!empty_exit || n.op == Op::alt)) {
        std::uint16_t widths[limit];
        for (size_t i = 0; i < tree.size(); ++i) {
          auto t = tree[i];
          unsigned width = 0;
          switch (t.op) {
            case Op::seq:
              width = widths[t.a] + widths[t.b];
              break;
            case Op::alt:
              width = std::min(widths[t.a], widths[t.b]);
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
          widths[i] = std::uint16_t(std::min(width, 65535u));
        }
        p.min_bytes = widths[root];
        if (empty_exit) empty_after = widths[n.a];
        return;
      }
      // Instructions are emitted backwards. The only forward edges are
      // loop bodies, which are optional at the split. A scalar consumes
      // at least one byte, so this lower bound also holds for UTF-8.
      std::uint16_t local[limit];
      std::vector<std::uint16_t> big;
      if (p.code.size() > limit) big.resize(p.code.size());
      auto widths = big.empty() ? local : big.data();
      widths[0] = 0;
      for (int i = 1; i < int(p.code.size()); ++i) {
        auto ins = p.code[i];
        auto width = widths[ins.b];
        if ((ins.op == Op::lazy || ins.op == Op::alt) && ins.a < i)
          width = std::min(width, widths[ins.a]);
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
      try {
        determinize([&](int state) { p.edges.push_back(state); });
      } catch (DfaOverflow) {
        p.rows.clear();
        p.edges.clear();
        // No native full-match table survives overflow. Unordered,
        // disjoint ranges may now share a lazy search column.
        if (!std::is_constant_evaluated() && p.width > 8 && p.names.size() == 1)
          p.width = partition_bytes(p.classes, p.sets, 256, has_boundary, 256);
      }
    }
    return std::move(p);
  }
};

}  // namespace rexc::detail

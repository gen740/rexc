#pragma once
#include "../compiler/program.hh"

namespace rexc::detail {

// Byte and scalar patterns use the same parser and Thompson lowering.
struct Parser {
  View pattern;
  bool dynamic = false;
  Error* report = nullptr;
  static constexpr size_t dynamic_limit = program_limit;
  static constexpr size_t static_limit = static_program_limit;
  bool wide_static = false;

  constexpr size_t instruction_limit() const {
    return dynamic ? dynamic_limit : wide_static ? static_limit : limit;
  }

  size_t pos = 0;
  Program p{};
  base::Vec<Node> tree{};

  constexpr int peek() const {
    return pos >= pattern.size() ? -1 : static_cast<unsigned char>(pattern[pos]);
  }

  constexpr bool take(int c) {
    if (peek() != c) return false;
    ++pos;
    return true;
  }

  constexpr bool failed() const { return report && report->detail.data(); }

  constexpr bool check(bool ok, View why) const {
    if (ok) return true;
    if (!report) invalid({pos, why});
    if (!failed()) *report = {pos, why};
    return false;
  }

  constexpr int node(Node n) {
    if (!check(tree.size() <
                   (dynamic || wide_static ? 2 * instruction_limit() : limit),
               "pattern too complex"))
      return 0;
    tree.push_back(n);
    return int(tree.size()) - 1;
  }

  constexpr int number() {
    if (!check(digit(peek()), "expected repetition count")) return 0;
    int n = 0;
    while (digit(peek())) {
      n = n * 10 + peek() - '0';
      if (!check(n <= int(instruction_limit()), "repetition too large"))
        return 0;
      ++pos;
    }
    return n;
  }

  // Return -1 for a set-valued escape.
  constexpr int character(Bits& out) {
    if (!check(peek() != -1, "expected character")) return -1;
    if (!take('\\')) return static_cast<unsigned char>(pattern[pos++]);
    int c = peek();
    if (!check(c >= 0, "trailing escape")) return -1;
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
        if (!check(digit(h) || (h >= 'a' && h <= 'f'),
                   "expected hexadecimal digit"))
          return -1;
        value = value * 16 + (digit(h) ? h - '0' : h - 'a' + 10);
        ++pos;
      }
      return value;
    }
    if (!letter(c) && !digit(c)) return c;
    if (!check(
            c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S',
            "unsupported escape"))
      return -1;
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
        if (!check(take('<') && letter(peek()), "expected group name")) return 0;
        name.offset = pos;
        while (letter(peek()) || digit(peek())) ++pos;
        name.length = pos - name.offset;
        if (!check(take('>'), "expected >")) return 0;
        for (size_t i = 1; i < p.names.size(); ++i) {
          auto n = p.names[i];
          if (!check(pattern.substr(n.offset, n.length) !=
                         pattern.substr(name.offset, name.length),
                     "duplicate name"))
            return 0;
        }
      }
    }
    int id = int(p.names.size());
    if (capture) {
      if (!check(
              size_t(id) < (dynamic || wide_static ? max_names : compact_names),
              "too many captures"))
        return 0;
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
        if (!check(dynamic || wide_static,
                   "multiline requires dynamic compilation"))
          return false;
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
    if (!check(take(':') && take(']'), "invalid named class")) return;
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
    } else if (!check(false, "unsupported named class"))
      return;
  }

  constexpr Bits byte_set() {
    Bits b;
    if (take('[')) {
      bool neg = take('^');
      if (take(']')) b.set(']');
      while (!take(']')) {
        if (failed()) return {};
        if (peek() == '[' && pattern.substr(pos, 2) == "[:") {
          named_class(b);
          continue;
        }
        int lo = character(b);
        if (peek() == '-' && pos + 1 < pattern.size() &&
            pattern[pos + 1] != ']') {
          ++pos;
          int hi = character(b);
          if (!check(lo >= 0 && hi >= lo, "invalid range")) return {};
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
      if (!check(View("*+?{}").find(char(peek())) == View::npos,
                 "unexpected quantifier"))
        return {};
      int c = character(b);
      if (c >= 0) b.set(c);
      fold(b);
    }
    return b;
  }

  bool has_boundary = false, has_anchor = false, has_alternation = false;

  template <class Alphabet>
  constexpr int atom(Alphabet alphabet) {
    if (pattern.substr(pos, 2) == R"(\b)") {
      pos += 2;
      has_boundary = true;
      return node({Op::boundary});
    }
    if (take('(')) {
      if constexpr (requires { *alphabet; }) {
        if (pattern.substr(pos, 4) == "?-u:") {
          pos += 4;
          int id = alphabet->raw_class(*this);
          if (!check(take(')'), "expected one raw byte class")) return 0;
          return node({Op::byte, id});
        }
      }
      bool saved = insensitive, dot = dot_all, lines = multiline,
           space = extended;
      int id = flags(':') ? 0 : open_group();
      if (failed()) return 0;
      int child = expression(alphabet);
      if (!check(take(')'), "expected )")) return 0;
      insensitive = saved;
      dot_all = dot;
      multiline = lines;
      extended = space;
      if constexpr (!requires { *alphabet; }) {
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
    if constexpr (requires { *alphabet; })
      return node({Op::byte, (*alphabet)(*this)});
    // Keep raw runs as one syntax node. A following quantifier binds
    // only the final byte, which must be parsed as a separate atom.
    if (!extended && (dynamic || (pattern.size() >= 128 && !insensitive))) {
      auto end = pos;
      while (end < pattern.size() &&
             ordinary_byte[static_cast<unsigned char>(pattern[end])])
        ++end;
      if (end > pos && end < pattern.size() &&
          View("*+?{").find(pattern[end]) != View::npos)
        --end;
      if (end - pos >= 2) {
        if (!check(end <= 0x7fffffff, "literal offset too large")) return 0;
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
    uint16_t ids[256]{};
  };

  SetCache* cache = nullptr;

  static constexpr uint64_t rotate(uint64_t bits, int n) {
    return (bits << n) | (bits >> (64 - n));
  }

  constexpr int intern_set(Bits b) {
    uint16_t* slot = nullptr;
    if (cache) {
      auto hash = b.words[0] ^ rotate(b.words[1], 13) ^ rotate(b.words[2], 31) ^
                  rotate(b.words[3], 47);
      auto index = (hash * 0x9e3779b97f4a7c15ULL) >> 56;
      // The cache is present from the first insertion and never erases
      // slots. An empty slot therefore proves the predicate is new.
      // Bound collision probes and retain the exact linear fallback.
      for (unsigned j = 0; j < 4; ++j) {
        slot = &cache->ids[(index + j) & 255];
        if (!*slot) {
          p.sets.push_back(b);
          *slot = uint16_t(p.sets.size());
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
  base::Vec<int> pending{};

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

  template <class Alphabet = decltype(nullptr)>
  constexpr int expression(Alphabet alphabet = nullptr) {
    if (!check(++nesting <= 64, "nesting too deep")) return 0;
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
        if (failed()) return 0;
        bool repeat = true;
        if (take('+'))
          lo = 1;
        else if (take('?'))
          hi = 1;
        else if (take('{')) {
          lo = number();
          hi = take(',') ? (digit(peek()) ? number() : -1) : lo;
          if (!check((hi < 0 || hi >= lo) && take('}'), "invalid repetition"))
            return 0;
          // Count the copies and optional splits missing from a source-size
          // estimate. Nested repeats still grow on demand during lowering.
          if (dynamic && tree[x].op == Op::byte)
            repeated_bytes += hi < 0 ? lo : 2 * hi - lo;
        } else
          repeat = take('*');
        if (repeat) {
          if (!check(tree[x].op != Op::begin && tree[x].op != Op::end &&
                         tree[x].op != Op::boundary,
                     "quantified anchor"))
            return 0;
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

  size_t repeated_bytes = 0;
  int nesting = 0, root = 0;
  size_t empty_after = 0;

  constexpr int emit(Node n) {
    if (n.op == Op::save)
      if (!check(valid_tag(n.a, p.names.size()), "invalid capture slot"))
        return 0;
    if (!check(p.code.size() < (instruction_limit()),
               "expanded program too large"))
      return 0;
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

  // Every edge out of a lowered subtree points to its continuation.
  // Lower the first copy once and rebase its local edges for each copy.
  // Predicate IDs, assertions and capture slots are shared, never rebased.
  constexpr int lower_copies(Node n, Op split, int exit) {
    const int base = int(p.code.size()), remaining = budget;
    const size_t before = p.length;
    const int entry = lower(n.a, exit);
    if (failed()) return 0;
    const int width = int(p.code.size()) - base;
    const int optional = n.c - n.b;
    const size_t total = size_t(base) + size_t(width) * n.c + optional;
    if (!check(total <= instruction_limit(), "expanded program too large"))
      return 0;
    auto extra = size_t(remaining - budget) * (n.c - 1);
    if (!check(extra < size_t(budget), "expansion limit exceeded")) return 0;
    budget -= int(extra);
    p.length += (p.length - before) * (n.c - 1);
    if (optional) p.straight = false;
    const bool shared = split == Op::alt && optional > 32 && !nullable(n.a);
    p.code.reserve_extra(total - p.code.size());
    int next = entry;
    if (optional) {
      next = int(p.code.size());
      p.code.push_reserved({split, entry, exit});
    }
    for (int i = 1; i < n.c; ++i) {
      const int delta = int(p.code.size()) - base;
      auto link = [&](int pc) { return pc == exit ? next : pc + delta; };
      for (int j = 0; j < width; ++j) {
        auto ins = p.code[base + j];
        ins.b = link(ins.b);
        if (ins.op == Op::alt || ins.op == Op::lazy) ins.a = link(ins.a);
        p.code.push_reserved(ins);
      }
      int body = link(entry);
      if (i < optional) {
        p.code.push_reserved({split, body, shared ? exit : next});
        next = int(p.code.size()) - 1;
      } else {
        next = body;
      }
    }
    return next;
  }

  constexpr int lower(int id, int next) {
    if (failed()) return 0;
    if (!check(--budget > 0, "expansion limit exceeded")) return 0;
    auto n = tree[id];
    switch (n.op) {
      case Op::empty:
        return next;
      case Op::literal:
        for (int j = n.b; j > n.a && !failed();) {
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
        has_alternation = true;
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
          if (!check(count < instruction_limit() &&
                         p.code.size() <= instruction_limit() - count,
                     "expanded program too large"))
            return 0;
          budget -= n.c;
          if (!check(budget > 0, "expansion limit exceeded")) return 0;
          p.code.reserve_extra(count);
          int exit = next;
          auto id = tree[n.a].a;
          bool shared = split == Op::alt && n.c - n.b > 32;
          // The expansion and instruction budgets were checked above.
          // Account for the uniform run once instead of per instruction.
          p.length += n.c;
          if (n.b != n.c) p.straight = false;
          for (int i = n.b; i < n.c; ++i) {
            int body = int(p.code.size());
            p.code.push_reserved({Op::byte, id, next});
            p.code.push_reserved({split, body, shared ? exit : next});
            next = body + 1;
          }
          for (int i = 0; i < n.b; ++i) {
            p.code.push_reserved({Op::byte, id, next});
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
          for (int i = n.b; i < n.c && !failed(); ++i)
            next = emit({split, lower(n.a, next), shared ? exit : next});
        }
        for (int i = 0; i < n.b && !failed(); ++i) next = lower(n.a, next);
        return next;
      }
      default:
        return emit({n.op, n.a, next});
    }
  }

  template <class Alphabet = decltype(nullptr)>
  constexpr void read_tree(Alphabet alphabet = nullptr) {
    tree.push_back({Op::empty});
    root = expression(alphabet);
    check(pos == pattern.size(), "unexpected )");
  }
};

}  // namespace rexc::detail

#pragma once
#include <algorithm>
#include <bit>
#include <utility>

#include "history.hh"
#include "program.hh"

namespace rexc::detail {

struct Compiler {
  static constexpr size_t state_limit = 512;

  static constexpr size_t dynamic_limit = program_limit;
  static constexpr size_t dynamic_states = 2048;
  View pattern;
  bool dynamic = false;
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
    check(tree.size() < (dynamic ? 2 * dynamic_limit : limit),
          "pattern too complex");
    tree.push_back(n);
    return int(tree.size()) - 1;
  }

  constexpr int number() {
    check(digit(peek()), "expected repetition count");
    int n = 0;
    while (digit(peek())) {
      n = n * 10 + peek() - '0';
      check(n <= int(dynamic ? dynamic_limit : limit), "repetition too large");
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
        check(take('<') && letter(peek()), "expected group name");
        name.offset = pos;
        while (letter(peek()) || digit(peek())) ++pos;
        name.length = pos - name.offset;
        check(take('>'), "expected >");
        for (auto n : p.names)
          check(pattern.substr(n.offset, n.length) !=
                    pattern.substr(name.offset, name.length),
                "duplicate name");
      }
    }
    int id = int(p.names.size());
    if (capture) {
      check(id <= 32, "too many captures");
      p.names.push_back(name);
    }
    return capture ? id : 0;
  }

  bool insensitive = false;

  constexpr void fold(Bits& b) const {
    if (!insensitive) return;
    for (int i = 'A'; i <= 'Z'; ++i)
      if (b.has(i) || b.has(i + 32)) {
        b.set(i);
        b.set(i + 32);
      }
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
      b.set('\n');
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

  bool has_boundary = false;

  constexpr int atom() {
    if (pattern.substr(pos, 2) == R"(\b)") {
      pos += 2;
      has_boundary = true;
      return node({Op::boundary});
    }
    if (take('(')) {
      bool saved = insensitive;
      int id = 0;
      if (pattern.substr(pos, 3) == "?i:") {
        insensitive = true;
        pos += 3;
      } else {
        id = open_group();
      }
      int child = expression();
      check(take(')'), "expected )");
      insensitive = saved;
      return id ? node({Op::group, child, id}) : child;
    }
    if (take('^')) return node({Op::begin});
    if (take('$')) return node({Op::end});
    // Keep raw runs as one syntax node. A following quantifier binds
    // only the final byte, which must be parsed as a separate atom.
    if (pattern.size() >= 128 && !insensitive) {
      auto end = pos;
      while (end < pattern.size() &&
             View(R"(\.[]()|^$*+?{})").find(pattern[end]) == View::npos)
        ++end;
      if (end > pos && end < pattern.size() &&
          View("*+?{").find(pattern[end]) != View::npos)
        --end;
      if (end - pos >= 2) {
        check(end <= 0x7fffffff, "literal offset too large");
        auto begin = pos;
        pos = end;
        return node({Op::literal, int(begin), int(end)});
      }
    }
    auto b = byte_set();
    int i = 0;
    while (i < int(p.sets.size()) && p.sets[i] != b) ++i;
    if (i == int(p.sets.size())) p.sets.push_back(b);
    return node({Op::byte, i});
  }

  // Balance long generated concatenations and alternatives before lowering.
  constexpr int join(Op op, std::vector<int>& ids) {
    if (ids.empty()) return 0;
    for (size_t n = ids.size(); n > 1; n = (n + 1) / 2) {
      for (size_t i = 0; i < n; i += 2)
        ids[i / 2] = i + 1 < n ? node({op, ids[i], ids[i + 1]}) : ids[i];
    }
    return ids[0];
  }

  constexpr int expression() {
    check(++nesting <= 64, "nesting too deep");
    int result = -1;
    bool balance = dynamic && pattern.size() > 512;
    std::vector<int> branches, terms;
    do {
      int seq = 0;
      while (peek() != -1 && peek() != ')' && peek() != '|') {
        if (pattern.substr(pos, 4) == "(?i)") {
          pos += 4;
          insensitive = true;
          continue;
        }
        int x = atom(), lo = 0, hi = -1;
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
          terms.push_back(x);
        else
          seq = seq ? node({Op::seq, seq, x}) : x;
      }
      if (balance) {
        branches.push_back(join(Op::seq, terms));
        terms.clear();
      } else
        result = result < 0 ? seq : node({Op::alt, result, seq});
    } while (take('|'));
    --nesting;
    return balance ? join(Op::alt, branches) : result;
  }

  int nesting = 0;

  constexpr int emit(Node n) {
    if (n.op == Op::save)
      check(valid_tag(n.a, p.names.size()), "invalid capture slot");
    check(p.code.size() < (dynamic ? dynamic_limit : limit),
          "expanded program too large");
    if (n.op == Op::alt || n.op == Op::lazy || n.op == Op::boundary)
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

  constexpr int lower(int id, int next) {
    check(--budget > 0, "expansion limit exceeded");
    auto n = tree[id];
    switch (n.op) {
      case Op::empty:
        return next;
      case Op::literal:
        for (int j = n.b; j > n.a;) {
          Bits b;
          b.set(static_cast<unsigned char>(pattern[--j]));
          size_t i = 0;
          while (i < p.sets.size() && p.sets[i] != b) ++i;
          if (i == p.sets.size()) p.sets.push_back(b);
          next = emit({Op::byte, int(i), next});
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
        if (n.c < 0) {
          int loop = emit({split, 0, next});
          int child = lower(n.a, loop);
          p.code[loop].a = child;
          // Split the initial choice from the loop back-edge for a
          // nullable star. Its first empty capture must outrank skipping it.
          next = !n.b && nullable(n.a) ? emit({split, child, next}) : loop;
        } else
          for (int i = n.b; i < n.c; ++i)
            next = emit({split, lower(n.a, next), next});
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

  constexpr void determinize(auto emit_edge) {
    check(!p.code.empty() && p.code.size() <= limit && p.width == 0 &&
              size_t(p.entry) < p.code.size(),
          "invalid DFA input");
    // A one-bit difference from the preceding byte starts a new class.
    // Merge all such boundaries a machine word at a time.
    Bits boundaries;
    boundaries.set(0);
    for (auto& set : p.sets) {
      std::uint64_t carry = 0;
      for (int i = 0; i < 4; ++i) {
        auto w = set.words[i];
        boundaries.words[i] |= w ^ ((w << 1) | carry);
        carry = w >> 63;
      }
    }
    // A boundary needs one bit of left context. Split the alphabet so
    // every transition has a consistent word classification on the right.
    if (has_boundary)
      for (int c = 1; c < 256; ++c)
        if (word(c) != word(c - 1)) boundaries.set(c);
    int reps[256];
    for_each(boundaries, [&](int c) {
      check(size_t(p.width) < std::size(reps), "DFA class limit exceeded");
      reps[p.width++] = c;
    });
    for (int i = 0; i < p.width; ++i) {
      int end = i + 1 == p.width ? 256 : reps[i + 1];
      std::fill(p.classes.begin() + reps[i], p.classes.begin() + end,
                static_cast<unsigned char>(i));
    }
    auto estimate = p.length + 2;
    p.rows.reserve(estimate);
    if (!std::is_constant_evaluated()) p.edges.reserve(estimate * p.width);
    // Intern the destinations before epsilon expansion. Many byte classes
    // share a destination, especially the rejecting state.
    std::vector<Bits> states;
    states.reserve(estimate);
    std::array<bool, dynamic_states> previous{};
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
    auto intern = [&](const Bits& raw, bool left) {
      auto slot = find(raw, left);
      if (index[slot]) return int(index[slot]);
      auto id = states.size();
      if (dynamic && id >= dynamic_states) throw DfaOverflow{};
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
    for (size_t i = 0; i < states.size(); ++i) {
      Bits active, crossing, final;
      for_each(states[i], [&](int j) {
        close(active, j, i == 0, false, false);
        if (has_boundary) close(crossing, j, i == 0, false, true);
        close(final, j, i == 0, true, previous[i]);
      });
      p.rows.push_back({final.has(0)});
      // At compile time visit only the classes accepted by each active
      // instruction. Keep the original class order for state numbering.
      if (std::is_constant_evaluated() && !has_boundary) {
        Bits targets[256]{};
        for_each(active, [&](int j) {
          auto n = p.code[j];
          if (n.op != Op::byte) return;
          auto mask = p.sets[n.a];
          for (int w = 0; w < 4; ++w) mask.words[w] &= boundaries.words[w];
          for_each(mask, [&](int c) { targets[p.classes[c]].set(n.b); });
        });
        for (int k = 0; k < p.width; ++k) emit_edge(intern(targets[k], false));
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
  }

  [[gnu::always_inline]] constexpr void parse() {
    auto bound = std::min<size_t>(limit, pattern.size());
    tree.reserve(std::min<size_t>(limit, 2 * bound + 1));
    p.sets.reserve(std::min<size_t>(bound, 32));
    p.code.reserve(std::min<size_t>(limit, bound + 2));
    tree.push_back({Op::empty});
    p.code.push_back({Op::accept});
    int root = expression();
    check(pos == pattern.size(), "unexpected )");
    auto n = tree[root];
    if (n.op == Op::repeat && n.c < 0 && tree[n.a].op == Op::byte) {
      p.run_set = tree[n.a].a;
      p.minimum = n.b;
    }
    p.entry = lower(root, 0);
  }

  constexpr Program build() {
    parse();
    if (p.code.size() <= limit && !(dynamic && History::supports(p))) {
      try {
        determinize([&](int state) { p.edges.push_back(state); });
      } catch (DfaOverflow) {
        p.rows.clear();
        p.edges.clear();
      }
    }
    return std::move(p);
  }
};

}  // namespace rexc::detail

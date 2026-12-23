#pragma once
#include "../base/storage.hh"
#include "../engine/run.hh"
#include "scan_class.hh"

namespace rexc::detail {

// Try prioritized paths with one set of registers. A fixed undo stack
// and a linear instruction budget bound speculative work. Returning false
// leaves output untouched so the caller can restart the ordered NFA.
struct OrderedScan {
  struct First {
    Bits bytes;
    bool empty = false, loop = false;
  };

  base::Vec<First> first;
  ClassRun rejected;
  bool anchored = false, skip_run = false;
  bool word_start = false, leading_run = false;
  unsigned char starts[256]{};

  bool build(const Program& p, auto predicate) {
    if (!p.min_bytes || p.names.size() > Names::compact || p.code.size() > limit)
      return false;
    first.resize(p.code.size());
    unsigned char mark[limit]{};
    auto visit = [&](auto&& self, int pc) -> bool {
      if (mark[pc]) return mark[pc] == 2;
      mark[pc] = 1;
      auto n = p.code[pc];
      auto& f = first[pc];
      if (n.op == Op::accept)
        f.empty = true;
      else if (n.op == Op::byte)
        f.bytes = predicate(n.a);
      else {
        if (!self(self, n.b)) return false;
        f.bytes = first[n.b].bytes;
        f.empty = first[n.b].empty;
        if (n.op == Op::alt || n.op == Op::lazy) {
          if (!self(self, n.a)) return false;
          auto body = p.code[n.a];
          // A greedy byte loop cannot give back any input when the
          // mandatory continuation starts with a disjoint byte.
          f.loop =
              n.op == Op::alt && body.op == Op::byte && body.b == pc && !f.empty;
          for (int k = 0; k < 4; ++k) {
            auto b = first[n.a].bytes.words[k];
            if (f.bytes.words[k] & b) f.loop = false;
            f.bytes.words[k] |= b;
          }
          f.empty |= first[n.a].empty;
        } else if (n.op != Op::save && n.op != Op::begin && n.op != Op::end &&
                   n.op != Op::boundary)
          return false;
      }
      mark[pc] = 2;
      return true;
    };
    for (int i = 0; i < int(p.code.size()); ++i)
      if (!visit(visit, i)) return false;
    return build_starts(p);
  }

 private:
  // Once first sets are known, byte and Unicode plans share the same
  // construction of the start table.
  bool build_starts(const Program& p) {
    auto head = p.code[p.entry];
    anchored = head.op == Op::begin && !head.a;
    int pc = p.entry;
    while (p.code[pc].op == Op::save || p.code[pc].op == Op::boundary ||
           p.code[pc].op == Op::begin)
      pc = p.code[pc].b;
    auto n = p.code[pc];
    // If the leading byte cannot occur inside the following run, a
    // failed lookahead can discard that entire run in one step.
    int after = n.b;
    if (n.op == Op::byte) {
      while (p.code[after].op == Op::save) after = p.code[after].b;
      if (first[after].loop) {
        skip_run = true;
        for (int i = 0; i < 256; ++i) {
          if (first[p.code[after].a].bytes.has(i)) {
            starts[i] |= 8;
            if (first[pc].bytes.has(i)) skip_run = false;
          }
          if (first[p.code[after].b].bytes.has(i)) starts[i] |= 16;
        }
      }
    }
    if (skip_run)
      for (unsigned c = 0; c < 128; ++c)
        if (!(starts[c] & 16)) rejected.masks[c & 15] |= 1u << (c >> 4);
    if (anchored && first[pc].loop) {
      leading_run = true;
      for (int i = 0; i < 128; ++i) {
        if (first[n.a].bytes.has(i)) starts[i] |= 32;
        if (first[n.b].bytes.has(i)) starts[i] |= 64;
      }
    }
    // Expand the first two predicates by machine word. Only a leading
    // boundary needs the word flag on the preceding byte.
    const auto& entry = first[p.entry].bytes;
    for (unsigned i = 0; i < 4; ++i) {
      auto a = entry.words[i];
      auto b = n.op == Op::byte ? first[n.b].bytes.words[i] : ~uint64_t{};
      for (unsigned j = 0; j < 64; ++j)
        starts[64 * i + j] |= ((a >> j) & 1) | (((b >> j) & 1) << 1);
    }
    if (head.op == Op::boundary) {
      word_start = true;
      for (int i = 0; i < 256; ++i) {
        if (word(i))
          starts[i] |= 4;
        else if (starts[i] & 1)
          word_start = false;
      }
    }
    return !first[p.entry].empty;
  }

 public:
  // A disjoint run must be followed by a member of its continuation
  // set. Only reject wholly ASCII blocks. A high byte needs scalar decoding.
  bool missing_continuation(View s) const {
    if (!skip_run || s.empty()) return false;
    s.remove_prefix(1);
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSSE3) || \
    defined(REXC_DETAIL_WASM)
    if (s.size() >= 16) return rejected.vector_test(s);
#endif
    for (unsigned char c : s)
      if (c >= 128 || (starts[c] & 16)) return false;
    return true;
  }

  bool possible(View s) const {
    if (!anchored || s.empty()) return true;
    unsigned c = static_cast<unsigned char>(s[0]);
    if (c >= 128) return true;
    if (!leading_run) return starts[c] & 1;
    size_t i = 0;
    while (starts[c] & 32) {
      if (++i == s.size()) return false;
      c = static_cast<unsigned char>(s[i]);
      if (c >= 128) return true;
    }
    return starts[c] & 64;
  }

  template <bool Ascii, bool Tagged = true, class Seek = decltype(nullptr)>
  bool search(const Program& p, View s, size_t start, Capture* out,
              Seek seek = nullptr) const {
    if (start > s.size() || s.size() - start < p.min_bytes ||
        (anchored && start))
      return true;

    struct Frame {
      int pc;
      size_t value;
    };

    Frame stack[128];
    size_t regs[2 * Names::compact];
    const size_t last = anchored ? 0 : s.size() - p.min_bytes;
    size_t budget =
        128 + base::min((View::npos - 128) / 32, s.size() - start) * 32;
    auto get = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    for (; start <= last; ++start) {
      if constexpr (!base::is_same_v<Seek, decltype(nullptr)>) {
        start = seek(start);
        if (start > last) return true;
      }
      if constexpr (Ascii) {
        if (p.min_bytes > 1) {
          // Skip ASCII start pairs with no possible two-byte continuation.
          // Crossing into non-ASCII always hands control to the scalar VM.
          while (start <= last) {
            auto a = get(start), b = get(start + 1);
            if ((a | b) >= 128) return false;
            if ((starts[a] & 1) && (starts[b] & 2)) break;
            ++start;
          }
          if (start > last) return true;
        }
      }
      if (Ascii && get(start) >= 128) return false;
      if (!(starts[get(start)] & 1)) continue;
      if (word_start && start && (starts[get(start - 1)] & 4)) continue;
      if (p.min_bytes > 1 && !(starts[get(start + 1)] & 2)) {
        if (Ascii && get(start + 1) >= 128) return false;
        continue;
      }
      if constexpr (Ascii) {
        if (skip_run && start + 1 < s.size() && (starts[get(start + 1)] & 8)) {
          size_t j = start + 1;
          while (j < s.size() && get(j) < 128 && (starts[get(j)] & 8)) ++j;
          if (j == s.size()) return true;
          if (get(j) >= 128) return false;
          if (!(starts[get(j)] & 16)) {
            start = j - 1;
            continue;
          }
        }
      }
      size_t top = 0, i = start;
      int pc = p.entry;
      if constexpr (Tagged) base::fill_n(regs, 2 * p.names.size(), View::npos);
      for (;;) {
        if (!budget-- || top == base::size(stack)) return false;
        auto n = p.code[pc];
        switch (n.op) {
          case Op::accept:
            out[0] = s.substr(start, i - start);
            if constexpr (!Tagged) return true;
            for (size_t j = 1; j < p.names.size(); ++j) {
              auto a = regs[j * 2], b = regs[j * 2 + 1];
              if (a <= b && b != View::npos)
                out[j] = s.substr(a, b - a);
              else
                out[j].reset();
            }
            return true;
          case Op::save:
            if constexpr (!Tagged) {
              pc = n.b;
              continue;
            }
            if (top) stack[top++] = {-1 - n.a, regs[n.a]};
            regs[n.a] = i;
            pc = n.b;
            continue;
          case Op::byte:
            if (i == s.size()) break;
            if (Ascii && get(i) >= 128) return false;
            if (!first[pc].bytes.has(get(i))) break;
            ++i;
            pc = n.b;
            continue;
          case Op::begin:
            if (i && (!n.a || s[i - 1] != '\n')) break;
            pc = n.b;
            continue;
          case Op::end:
            if (i < s.size() && (!n.a || s[i] != '\n')) break;
            pc = n.b;
            continue;
          case Op::boundary:
            if (Ascii &&
                ((i && get(i - 1) >= 128) || (i < s.size() && get(i) >= 128)))
              return false;
            if ((i && word(get(i - 1))) == (i < s.size() && word(get(i)))) break;
            pc = n.b;
            continue;
          case Op::alt:
          case Op::lazy: {
            if (Ascii && i < s.size() && get(i) >= 128) return false;
            if (first[pc].loop) {
              while (i < s.size() && first[n.a].bytes.has(get(i))) {
                if (!budget--) return false;
                ++i;
              }
              if (Ascii && i < s.size() && get(i) >= 128) return false;
              pc = n.b;
              continue;
            }
            auto viable = [&](int j) {
              return first[j].empty ||
                     (i < s.size() && first[j].bytes.has(get(i)));
            };
            if (n.op == Op::lazy) base::swap(n.a, n.b);
            if (viable(n.a)) {
              if (viable(n.b)) stack[top++] = {n.b, i};
              pc = n.a;
              continue;
            }
            if (viable(n.b)) {
              pc = n.b;
              continue;
            }
            break;
          }
          default:
            return false;
        }
        while (top && stack[top - 1].pc < 0) {
          auto f = stack[--top];
          regs[-1 - f.pc] = f.value;
        }
        if (!top) break;
        auto f = stack[--top];
        pc = f.pc;
        i = f.value;
      }
    }
    return true;
  }
};

}  // namespace rexc::detail

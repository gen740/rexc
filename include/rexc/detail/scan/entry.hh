#pragma once
#include "../base/storage.hh"
#include "../engine/run.hh"

namespace rexc::detail {

// Cache the ordered epsilon closure of a large pattern's entry, separately
// for positions on and off a word boundary. Each opening/closing tag along
// such a path is written at the same position. A linked list shares prefixes.
struct Entry {
  struct Path {
    int pc, tags;
  };

  struct Tag {
    int slot, prev;
  };

  base::Vec<Tag> saves{1};
  base::Vec<Path> starts[2][256];

  bool build(const Program& p) {
    if (p.code.size() <= limit || p.straight) return false;
    size_t entries = 0;
    for (int boundary = 0; boundary <= 1; ++boundary) {
      base::Vec<bool> visited(p.code.size());
      auto stack = base::Vec<Path>::one({p.entry, 0});
      while (!stack.empty()) {
        auto path = stack.back();
        stack.pop_back();
        if (visited[path.pc]) continue;
        visited[path.pc] = true;
        auto n = p.code[path.pc];
        switch (n.op) {
          case Op::byte:
            for (int i = 0; i < 256; ++i)
              if (p.sets[n.a].has(i)) {
                if (++entries > 65536) return false;
                starts[boundary][i].push_back(path);
              }
            break;
          case Op::save:
            if (!valid_tag(n.a, p.names.size())) return false;
            saves.push_back({n.a, path.tags});
            stack.push_back({n.b, int(saves.size() - 1)});
            break;
          case Op::boundary:
            if (boundary) stack.push_back({n.b, path.tags});
            break;
          case Op::lazy:
          case Op::alt:
            stack.push_back({n.op == Op::lazy ? n.a : n.b, path.tags});
            stack.push_back({n.op == Op::lazy ? n.b : n.a, path.tags});
            break;
          default:
            // Nullable or position-dependent entries use the full closure.
            return false;
        }
      }
    }
    return true;
  }

  // A short subject may reach only a handful of instructions in a
  // large expression. Visit the seeded alternatives in priority order.
  // Save tag writes along the current path, with a checkpoint per split.
  // No partial result escapes if the fixed work or space budget runs out.
  template <bool CaptureTags = true>
  [[gnu::noinline]] bool probe(const Program& p, View s, size_t start,
                               Capture* out) const {
    struct Choice {
      int pc;
      size_t pos, used;
    };

    struct Write {
      int slot;
      size_t pos;
    };

    Choice stack[64];
    Write log[64];
    int fuel = 2048;
    for (; start < s.size() && s.size() - start >= p.min_bytes; ++start) {
      auto c = static_cast<unsigned char>(s[start]);
      bool boundary =
          word(c) != (start && word(static_cast<unsigned char>(s[start - 1])));
      for (auto path : starts[boundary][c]) {
        size_t pos = start + 1, top = 0, used = 0;
        int pc = p.code[path.pc].b;
        for (;;) {
          if (!fuel--) return false;
          auto n = p.code[pc];
          pc = n.b;
          switch (n.op) {
            case Op::accept: {
              out[0] = s.substr(start, pos - start);
              if constexpr (!CaptureTags) return true;
              if (p.names.size() == 1) return true;
              size_t offsets[2 * Names::capacity];
              base::fill_n(offsets, 2 * p.names.size(), View::npos);
              for (int t = path.tags; t; t = saves[t].prev)
                offsets[saves[t].slot] = start;
              for (size_t i = 0; i < used; ++i)
                offsets[log[i].slot] = log[i].pos;
              for (size_t i = 1; i < p.names.size(); ++i) {
                auto lo = offsets[2 * i], hi = offsets[2 * i + 1];
                if (lo <= hi && hi != View::npos) out[i] = s.substr(lo, hi - lo);
              }
              return true;
            }
            case Op::byte:
              if (pos < s.size() &&
                  p.sets[n.a].has(static_cast<unsigned char>(s[pos]))) {
                ++pos;
                continue;
              }
              break;
            case Op::save:
              if constexpr (!CaptureTags) continue;
              if (used == base::size(log) || !valid_tag(n.a, p.names.size()))
                return false;
              log[used++] = {n.a, pos};
              continue;
            case Op::alt:
            case Op::lazy:
              if (top == base::size(stack)) return false;
              stack[top++] = {n.op == Op::alt ? n.b : n.a, pos, used};
              pc = n.op == Op::alt ? n.a : n.b;
              continue;
            case Op::begin:
              if (n.a && s[pos - 1] == '\n') continue;
              break;
            case Op::end:
              if (pos == s.size() || (n.a && s[pos] == '\n')) continue;
              break;
            case Op::boundary:
              if (word(static_cast<unsigned char>(s[pos - 1])) !=
                  (pos < s.size() && word(static_cast<unsigned char>(s[pos]))))
                continue;
              break;
            default:
              return false;
          }
          if (!top) break;
          auto back = stack[--top];
          pc = back.pc;
          pos = back.pos;
          used = back.used;
        }
      }
    }
    return true;
  }

  void seed(const Program& p, View s, size_t pos, size_t* seen, size_t stride,
            size_t* next, size_t& count) const {
    if (pos == s.size()) return;
    auto c = static_cast<unsigned char>(s[pos]);
    bool boundary =
        word(c) != (pos && word(static_cast<unsigned char>(s[pos - 1])));
    for (auto [pc, tags] : starts[boundary][c]) {
      if (seen[pc] == pos + 1) continue;
      auto target = p.code[pc].b;
      auto t = p.code[target];
      if (t.op == Op::byte &&
          (pos + 1 == s.size() || !p.sets[t.a].has((unsigned char)s[pos + 1])))
        continue;
      seen[pc] = pos + 1;
      auto dst = next + count++ * (stride + 1);
      *dst++ = target;
      dst[0] = pos;
      base::fill_n(dst + 1, stride - 1, View::npos);
      for (int i = tags; i; i = saves[i].prev) dst[saves[i].slot] = pos;
    }
  }
};

}  // namespace rexc::detail

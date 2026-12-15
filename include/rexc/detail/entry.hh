#pragma once
#include "program.hh"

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

  std::vector<Tag> saves{{0, 0}};
  std::vector<Path> starts[2][256];

  bool build(const Program& p) {
    if (p.code.size() <= limit || p.straight) return false;
    size_t entries = 0;
    for (int boundary = 0; boundary <= 1; ++boundary) {
      std::vector<bool> visited(p.code.size());
      std::vector<Path> stack{{p.entry, 0}};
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
      std::fill_n(dst + 1, stride - 1, View::npos);
      for (int i = tags; i; i = saves[i].prev) dst[saves[i].slot] = pos;
    }
  }
};

}  // namespace rexc::detail

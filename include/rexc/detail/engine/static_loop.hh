#pragma once
#include "../base/util.hh"
#include "tagged_loops.hh"
#include "threads.hh"

namespace rexc::detail {

// The first live thread outranks every remaining branch. Follow a
// capture-free self-loop on this thread only. A success outranks the
// discarded work. On failure, retry once with the ordinary machine.
template <const auto& Graph>
struct StaticLoop {
  using Mask = TaggedLoops::Mask;
  static constexpr auto plan = [] {
    TaggedLoops result;
    if constexpr (Graph.code.size() > 64 || Graph.code.size() < 3 ||
                  Graph.names.size() > inline_slots)
      return result;
    if constexpr (requires { Graph.mixed; })
      if (Graph.mixed) return result;
    auto ascii = [](int id) {
      if constexpr (requires { Graph.ascii; })
        return Graph.ascii[id];
      else
        return Graph.sets[id];
    };
    Mask wide = 0;
    for (size_t pc = 1; pc < Graph.code.size(); ++pc) {
      auto n = Graph.code[pc];
      if (n.op == Op::boundary) return result;
      if (n.op != Op::alt && n.op != Op::lazy) continue;
      auto body = Graph.code[n.a];
      if (body.op != Op::byte || body.b != int(pc)) continue;
      auto bytes = ascii(body.a);
      bytes.set('\n');
      if ((bytes.words[0] & bytes.words[1]) == ~Mask{}) wide |= Mask{1} << n.a;
    }
    if (!wide) return result;
    Mask predicates[128]{};
    for (size_t pc = 1; pc < Graph.code.size(); ++pc) {
      auto n = Graph.code[pc];
      if (n.op != Op::byte) continue;
      auto bytes = ascii(n.a);
      for (unsigned i = 0; i < 128; ++i)
        if (bytes.has(i)) predicates[i] |= Mask{1} << pc;
    }
    result.build(Graph, wide, [&](int i) { return predicates[i]; });
    return result;
  }();
  static constexpr bool enabled = plan.greedy || plan.lazy;

  struct Bytes {
    size_t next = 0;
    int byte = 0;

    void read(View s, size_t pos) {
      next = pos + 1;
      byte = pos < s.size() ? static_cast<unsigned char>(s[pos]) : 0;
    }

    bool accepts(int id) const { return Graph.sets[id].has(byte); }

    bool boundary(View s, size_t pos) const {
      bool left = pos && word(static_cast<unsigned char>(s[pos - 1]));
      return left != (pos < s.size() && word(byte));
    }
  };

  template <class Cursor>
  struct Trial : Cursor {
    bool* attempted;

    size_t jump(View s, size_t at, size_t pc) const {
      if (*attempted || s.size() - at < 128) return at;
      Mask active = Mask{1} << pc;
      size_t end = at;
      if (plan.greedy & active) {
        end = plan.greedy_end(s, at);
      } else if (plan.lazy & active) {
        end = plan.quiet.skip_blocks(s, at);
      }
      if (end - at < 64) return at;
      *attempted = true;
      return end;
    }
  };

  template <class Cursor = Bytes>
  static bool run(View s, Mode mode, size_t pos, Capture* out,
                  Cursor cursor = {}) {
    if (mode == Mode::full && !plan.possible_end(s)) return true;
    if (!pos && mode != Mode::full && plan.bounded) {
      auto end = plan.limit(s);
      if (!end) return true;
      s = s.substr(0, end);
    }
    constexpr auto lanes = [] {
      if constexpr (requires { Graph.lanes; })
        return Graph.lanes;
      else
        return Graph.code.size();
    }();
    base::Array<size_t, ThreadMachine::storage_words(Graph.code.size(), lanes,
                                                     Graph.names.size() * 2)>
        scratch;
    bool attempted = false;
    ThreadMachine::threads(Graph, s, mode, pos, out, scratch,
                           Trial<Cursor>{cursor, &attempted});
    if (!attempted || out[0]) return true;
    base::fill_n(out, Graph.names.size(), Capture{});
    return false;
  }
};

}  // namespace rexc::detail

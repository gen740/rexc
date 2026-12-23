#pragma once
#include "instruction.hh"

namespace rexc::detail {

template <class Program, class View>
struct ByteCursor {
  const Program& program;
  size_t next = 0;
  unsigned char value = 0;

  constexpr void read(View s, size_t pos) {
    next = pos + 1;
    value = pos < s.size() ? static_cast<unsigned char>(s[pos]) : 0;
  }

  constexpr bool accepts(int id) const { return program.sets[id].has(value); }

  constexpr bool boundary(View s, size_t pos) const {
    return (pos && word(static_cast<unsigned char>(s[pos - 1]))) !=
           (pos < s.size() && word(value));
  }
};

// Ordered Thompson closure over caller-owned scratch. The cursor supplies
// the alphabet. Each program counter is visited at most once per position.
struct OrderedClosure {
  // A visit stamp and a two-word work item per PC, two thread banks and seed
  // tags.
  static constexpr size_t storage_words(size_t width, size_t lanes,
                                        size_t stride) {
    return 3 * width + 2 * lanes * (stride + 1) + stride;
  }

  template <bool Tagged, class View>
  static constexpr void walk(const auto& p, View text, Mode mode, size_t pos,
                             auto* out, size_t* seen, auto cursor, auto entry,
                             size_t width, size_t stride, size_t lanes,
                             auto fail) {
    for (size_t i = 0; i < width; ++i) seen[i] = 0;
    auto todo = seen + width;
    auto current = todo + 2 * width;
    auto next = current + lanes * (stride + 1);
    auto init = next + lanes * (stride + 1);
    for (size_t i = 0; i < stride; ++i) init[i] = View::npos;
    size_t active = 0;
    bool found = false;
    for (;; pos = cursor.next) {
      if constexpr (requires { cursor.skip(text, pos); }) {
        if (!active && !found && mode == Mode::search) {
          pos = cursor.skip(text, pos);
          if (pos == View::npos) return;
        }
      }
      if constexpr (requires { cursor.jump(text, pos, *current); }) {
        if (active) {
          auto to = cursor.jump(text, pos, *current);
          if (to != pos) {
            pos = to;
            active = 1;
            found = false;
            out[0].reset();
            if (mode == Mode::search) mode = Mode::prefix;
          }
        }
      }
      cursor.read(text, pos);
      size_t count = 0;
      bool seed = !found && (mode == Mode::search || !pos);
      bool stop = false;
      for (size_t i = 0;
           i < active + (seed && (!Tagged || entry == nullptr)) && !stop; ++i) {
        auto regs = current + i * (stride + 1);
        size_t pc;
        if (i == active) {
          pc = p.entry;
          regs = init;
          if constexpr (Tagged) init[0] = pos;
        } else
          pc = *regs++;
        if constexpr (requires { cursor.delay(0); }) {
          // A scalar thread in a mixed byte/scalar expression waits for
          // its remaining continuation bytes without losing priority.
          if (pc >= width) {
            if (count >= lanes) return fail("pending thread limit exceeded");
            auto dst = next + count++ * (stride + 1);
            *dst++ = pc - width;
            for (size_t j = 0; j < stride; ++j) dst[j] = regs[j];
            continue;
          }
        }
        size_t top = 0;
        for (;;) {
          if (seen[pc] != pos + 1) {
            seen[pc] = pos + 1;
            auto n = p.code[pc];
            switch (n.op) {
              case Op::accept:
                if (mode != Mode::full || pos == text.size()) {
                  if constexpr (!Tagged) {
                    // Existence has no priority or span to resolve.
                    out[0] = text.substr(pos, 0);
                    return;
                  }
                  found = stop = true;
                  out[0] = text.substr(regs[0], pos - regs[0]);
                  for (size_t j = 2; j < stride; j += 2) {
                    auto lo = regs[j], hi = regs[j + 1];
                    if (lo > hi || hi == View::npos)
                      out[j / 2].reset();
                    else
                      out[j / 2] = text.substr(lo, hi - lo);
                  }
                }
                break;
              case Op::byte:
                if (pos < text.size() && cursor.accepts(n.a)) {
                  if (count >= lanes)
                    return fail("pending thread limit exceeded");
                  auto dst = next + count++ * (stride + 1);
                  if constexpr (requires { cursor.delay(0); })
                    *dst++ = n.b + width * cursor.delay(n.a);
                  else
                    *dst++ = n.b;
                  for (size_t j = 0; j < stride; ++j) dst[j] = regs[j];
                }
                break;
              case Op::alt:
              case Op::lazy:
                if (top >= 2 * width) return fail("worklist limit exceeded");
                todo[top++] = n.op == Op::alt ? n.b : n.a;
                todo[top++] = 0;
                pc = n.op == Op::alt ? n.a : n.b;
                continue;
              case Op::save:
                if constexpr (!Tagged) {
                  pc = n.b;
                  continue;
                }
                if (top >= 2 * width || !valid_tag(n.a, p.names.size()))
                  return fail("invalid saved tag");
                todo[top++] = width + n.a;
                todo[top++] = regs[n.a];
                regs[n.a] = pos;
                pc = n.b;
                continue;
              case Op::begin:
                if (!pos || (n.a && text[pos - 1] == '\n')) {
                  pc = n.b;
                  continue;
                }
                break;
              case Op::end:
                if (pos == text.size() || (n.a && text[pos] == '\n')) {
                  pc = n.b;
                  continue;
                }
                break;
              case Op::boundary:
                if (cursor.boundary(text, pos)) {
                  pc = n.b;
                  continue;
                }
                break;
              default:
                break;
            }
          }
          if (stop) break;
          while (top && todo[top - 2] >= width) {
            regs[todo[top - 2] - width] = todo[top - 1];
            top -= 2;
          }
          if (!top) break;
          top -= 2;
          pc = todo[top];
        }
      }
      if constexpr (Tagged && requires {
                      entry->seed(p, text, pos, seen, stride, next, count);
                    })
        if (entry && seed && !found)
          entry->seed(p, text, pos, seen, stride, next, count);
      if (pos == text.size() || (!count && (found || mode != Mode::search)))
        return;
      active = count;
      auto previous = current;
      current = next;
      next = previous;
    }
  }
};

}  // namespace rexc::detail

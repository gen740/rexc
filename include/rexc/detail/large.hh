#pragma once
#include <memory>
#include <string>

#include "history.hh"
#include "run.hh"

namespace rexc::detail {

// Programs too large for byte-sized PCs use a worklist. Each instruction
// enters the closure once per input position. A saved tag restoration and a
// deferred alternative each occupy one pair of words on the explicit stack.
struct LargePlan {
  std::unique_ptr<History> history;
  std::string literal;
  std::vector<size_t> failure;

  explicit LargePlan(const Program& p) {
    if (History::supports(p)) history = std::make_unique<History>(p);
    if (!p.straight || p.names.size() != 1) return;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op != Op::byte) return;
      Interval r(p.sets[n.a]);
      if (r.lo != r.hi) return;
      literal.push_back(char(r.lo));
    }
    index();
  }

  explicit LargePlan(View bytes) : literal(bytes) { index(); }

  void index() {
    failure.resize(literal.size());
    for (size_t i = 1, j = 0; i < literal.size(); ++i) {
      while (j && literal[i] != literal[j]) j = failure[j - 1];
      failure[i] = j += (literal[i] == literal[j]);
    }
  }

  void run(const Program& p, View text, Mode mode, size_t pos, Capture* out,
           std::vector<size_t>& scratch) const {
    if (pos > text.size()) return;
    if (history) {
      if (mode == Mode::full) {
        if (history->full(text)) out[0] = text;
      } else {
        auto hit = history->scan(text, pos, mode == Mode::search);
        if (!hit.empty()) out[0] = hit;
      }
      return;
    }
    if (!failure.empty()) {
      if (mode != Mode::search) {
        if (text.starts_with(literal) &&
            (mode != Mode::full || text.size() == literal.size()))
          out[0] = text.substr(0, literal.size());
        return;
      }
      for (size_t j = 0; pos < text.size(); ++pos) {
        while (j && text[pos] != literal[j]) j = failure[j - 1];
        j += text[pos] == literal[j];
        if (j == literal.size()) {
          out[0] = text.substr(pos + 1 - j, j);
          return;
        }
      }
      return;
    }
    if (p.straight) {
      straight_match(p, text, mode, pos, out, {});
      return;
    }
    size_t width = p.code.size(), stride = 2 * p.names.size();
    if (!width || width > program_limit || !stride || stride > 66)
      throw Error{0, "invalid large program"};
    scratch.resize(width * (5 + 2 * stride));
    auto seen = scratch.data();
    std::fill_n(seen, width, 0);
    auto todo = seen + width;
    auto current = todo + 2 * width;
    auto next = current + width * (stride + 1);
    size_t active = 0;
    bool found = false;
    for (;; ++pos) {
      size_t count = 0;
      bool seed = !found && (mode == Mode::search || !pos);
      bool stop = false;
      for (size_t i = 0; i < active + seed && !stop; ++i) {
        size_t init[66];
        auto regs = current + i * (stride + 1);
        size_t pc;
        if (i == active) {
          pc = p.entry;
          regs = init;
          std::fill_n(init, stride, View::npos);
          init[0] = pos;
        } else
          pc = *regs++;
        size_t top = 0;
        for (;;) {
          if (seen[pc] != pos + 1) {
            seen[pc] = pos + 1;
            auto n = p.code[pc];
            switch (n.op) {
              case Op::accept:
                if (mode != Mode::full || pos == text.size()) {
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
                if (pos < text.size() &&
                    p.sets[n.a].has((unsigned char)text[pos])) {
                  if (count >= width)
                    throw Error{0, "pending thread limit exceeded"};
                  auto dst = next + count++ * (stride + 1);
                  *dst++ = n.b;
                  std::copy_n(regs, stride, dst);
                }
                break;
              case Op::alt:
              case Op::lazy:
                if (top >= 2 * width) throw Error{0, "worklist limit exceeded"};
                todo[top++] = n.op == Op::alt ? n.b : n.a;
                todo[top++] = 0;
                pc = n.op == Op::alt ? n.a : n.b;
                continue;
              case Op::save:
                if (top >= 2 * width || !valid_tag(n.a, p.names.size()))
                  throw Error{0, "invalid saved tag"};
                todo[top++] = width + n.a;
                todo[top++] = regs[n.a];
                regs[n.a] = pos;
                pc = n.b;
                continue;
              case Op::begin:
                if (!pos) {
                  pc = n.b;
                  continue;
                }
                break;
              case Op::end:
                if (pos == text.size()) {
                  pc = n.b;
                  continue;
                }
                break;
              case Op::boundary:
                if ((pos && word((unsigned char)text[pos - 1])) !=
                    (pos < text.size() && word((unsigned char)text[pos]))) {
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
      if (pos == text.size() || (!count && (found || mode != Mode::search)))
        return;
      active = count;
      std::swap(current, next);
    }
  }
};

}  // namespace rexc::detail

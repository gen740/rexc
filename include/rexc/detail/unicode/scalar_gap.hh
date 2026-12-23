#pragma once
#include "../base/util.hh"
#include "../scan/scan_class.hh"
#include "scalar_utf8.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// A greedy wildcard between anchored fields need not carry captures
// through its interior. Read the suffix backwards only when every loop
// has a mandatory, disjoint predecessor. This fixes the suffix boundary
// independently of the width of the wildcard and the priority of its exit.
struct ScalarGap {
  struct Field {
    int set = -1;
    bool repeat = false;
  };

  static constexpr unsigned capacity = 16;
  Field fields[capacity]{};
  unsigned char cuts[detail::inline_tags]{};
  unsigned head = 0, used = 0, groups = 0;
  bool optional = false;
  Utf8Run middle;
  detail::ClassRun ascii;

  static constexpr ScalarGap inspect(const auto& p, bool mixed, auto spans) {
    using detail::Op;
    if (mixed || p.names.size() < 2 || p.names.size() > detail::inline_slots ||
        p.code.empty() || p.code.size() > 96)
      return {};
    auto start = p.code[p.entry];
    if (start.op != Op::begin || start.a) return {};
    ScalarGap g;
    base::fill_n(g.cuts, detail::inline_tags, 255);
    int pc = start.b;
    auto put = [&](int id, bool repeat) {
      if (g.used == base::size(g.fields)) return false;
      g.fields[g.used++] = {id, repeat};
      return true;
    };
    auto separate = [&](int i, int j) {
      return disjoint(spans(g.fields[i].set), spans(g.fields[j].set));
    };
    for (size_t fuel = p.code.size(); pc && fuel; --fuel) {
      auto here = pc;
      auto n = p.code[pc];
      if (n.op == Op::end && !n.a && !n.b) {
        if (!g.head || g.used == g.head + 1) return {};
        // An optional gap can also exit straight from the last head
        // field. Both paths must yield the same suffix boundary.
        if (g.optional && g.fields[g.head + 1].repeat &&
            !separate(g.head - 1, g.head + 1))
          return {};
        for (size_t i = 2; i < 2 * p.names.size(); ++i)
          if (g.cuts[i] == 255) return {};
        g.groups = p.names.size();
        return g;
      }
      pc = n.b;
      if (n.op == Op::save) {
        if (!detail::valid_tag(n.a, p.names.size())) return {};
        g.cuts[n.a] = g.used;
      } else if (n.op == Op::byte) {
        auto next = p.code[pc];
        bool repeat = false;
        if (next.op == Op::alt) {
          auto body = p.code[next.a];
          repeat = body.op == Op::byte && body.a == n.a && body.b == pc;
          if (repeat) pc = next.b;
        }
        if (!put(n.a, repeat)) return {};
        if (g.used > 1 && (g.head ? repeat : g.fields[g.used - 2].repeat) &&
            !separate(g.used - 2, g.used - 1))
          return {};
      } else if (n.op == Op::alt && !g.head && g.used) {
        g.optional = p.code[n.a].op == Op::alt;
        auto split = g.optional ? n.a : here;
        auto loop = p.code[split];
        auto body = p.code[loop.a];
        auto delimiter = p.code[loop.b];
        if (loop.op != Op::alt || body.op != Op::byte || body.b != split ||
            delimiter.op != Op::byte || (g.optional && delimiter.b != n.b))
          return {};
        auto all = spans(body.a);
        if (all.empty() || all.back().hi != 0x10ffff || all.back().lo > 128)
          return {};
        for (int c = 0; c < 128; ++c)
          if (!contains(all, c))
            g.middle.reject.set(c);
          else
            g.ascii.masks[c & 15] |= 1u << (c >> 4);
        g.head = g.used;
        if (!put(delimiter.a, false)) return {};
        pc = delimiter.b;
      } else
        return {};
    }
    return {};
  }

  bool match(View s, detail::Capture* out, auto has) const {
    size_t edges[capacity + 1];
    size_t end = edges[used] = s.size();
    for (unsigned i = used; i > head + 1; --i) {
      auto field = fields[i - 1];
      auto prev = utf8::impl::previous(s, end);
      if (!has(field.set, prev.value)) return false;
      end = prev.start;
      if (field.repeat) {
        while (end) {
          prev = utf8::impl::previous(s, end);
          if (!has(field.set, prev.value)) break;
          end = prev.start;
        }
      }
      edges[i - 1] = end;
    }
    auto delimiter = utf8::impl::previous(s, end);
    size_t limit = optional ? end : delimiter.start;
    size_t pos = edges[0] = 0;
    for (unsigned i = 0; i < head; ++i) {
      auto field = fields[i];
      if (pos == limit || !has(field.set, utf8::impl::read(s, pos)))
        return false;
      if (field.repeat) {
        while (pos < limit) {
          auto next = pos;
          if (!has(field.set, utf8::impl::read(s, next))) break;
          pos = next;
        }
      }
      edges[i + 1] = pos;
    }
    if (pos != end || !optional) {
      if (!has(fields[head].set, delimiter.value) || pos > delimiter.start)
        return false;
      auto body = s.substr(pos, delimiter.start - pos);
      auto ascii_end = ascii.skip_blocks(body, 0);
      for (auto i = middle.skip(body, ascii_end); i < body.size();) {
        int cp = utf8::impl::read(body, i);
        if (cp < 0 || (cp < 128 && middle.reject.has(cp))) return false;
      }
    }
    out[0] = s;
    for (unsigned i = 1; i < groups; ++i) {
      auto a = edges[cuts[2 * i]], b = edges[cuts[2 * i + 1]];
      out[i] = s.substr(a, b - a);
    }
    return true;
  }
};

}  // namespace rexc::unicode::impl

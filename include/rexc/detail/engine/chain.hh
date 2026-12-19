#pragma once
#include "../scan/delimited.hh"
#include "run.hh"

namespace rexc::detail {

// An anchored chain of single-byte predicates. Coalesce adjacent
// repetitions and assign capture boundaries to the resulting cuts.
template <bool Frozen>
struct BasicChain {
  struct Field {
    unsigned char table[256]{};
    unsigned minimum = 0;
    bool loop = false;
    int excluded = -1;
  };

  struct InlineFields {
    Field data[32]{};
    size_t used = 0;

    constexpr Field& emplace_back() { return data[used++]; }

    constexpr size_t size() const { return used; }

    constexpr bool empty() const { return !used; }

    constexpr const Field* begin() const { return data; }

    constexpr const Field* end() const { return data + used; }

    constexpr const Field& operator[](size_t i) const { return data[i]; }
  };

  std::conditional_t<Frozen, InlineFields, std::vector<Field>> fields;
  unsigned char cut[inline_tags]{};
  bool boundary = false, end = false;
  size_t optional = View::npos;
  unsigned optional_tags = 0;

  constexpr bool build(const auto& p) {
    auto begin = p.code[p.entry];
    if (begin.op != Op::begin || begin.a || p.names.size() > inline_slots ||
        p.names.size() < 2 || !p.min_bytes || p.code.size() > limit)
      return false;
    int pc = begin.b;
    if constexpr (!Frozen) fields.reserve(p.names.size() - 1);
    bool saved[inline_tags]{};
    int loop = -1;
    while (pc) {
      auto n = p.code[pc];
      if (n.op == Op::save) {
        if (!valid_tag(n.a, p.names.size()) || saved[n.a]) return false;
        saved[n.a] = true;
        if (optional != View::npos) optional_tags |= 1u << n.a;
        cut[n.a] = static_cast<unsigned char>(fields.size());
        pc = n.b;
        continue;
      }
      if (n.op == Op::boundary || n.op == Op::end) {
        if (n.b || n.a || (loop >= 0 && n.op == Op::boundary)) return false;
        boundary = n.op == Op::boundary;
        end = !boundary;
        break;
      }
      // A terminal optional field can be omitted only at EOF. Its
      // leading predicate must be disjoint from a preceding loop.
      if (n.op == Op::alt && n.a < pc && n.b && p.code[n.b].op == Op::end &&
          !p.code[n.b].a && !p.code[n.b].b && optional == View::npos) {
        optional = fields.size();
        pc = n.a;
        continue;
      }
      unsigned min = 0;
      int id = -1;
      if (n.op == Op::byte) {
        id = n.a;
        do {
          ++min;
          pc = n.b;
          n = p.code[pc];
        } while (n.op == Op::byte && n.a == id);
      }
      int star = Delimited::star(p, pc);
      if (id < 0 && star < 0) return false;
      if (id < 0) id = star;
      if (loop >= 0 && (!min || !Candidate::disjoint(p.sets[loop], p.sets[id])))
        return false;
      loop = star == id ? id : -1;
      if (loop >= 0) pc = n.b;
      if (fields.size() == 32) return false;
      auto& f = fields.emplace_back();
      f.loop = loop >= 0;
      f.minimum = min;
      if (f.loop) {
        auto inverse = p.sets[id];
        inverse.invert();
        Interval r(inverse);
        if (r.lo == r.hi) f.excluded = r.lo;
      }
      p.sets[id].expand(f.table);
    }
    for (size_t i = 2; i < p.names.size() * 2; ++i)
      if (!saved[i]) return false;
    if (optional != View::npos) {
      if (!end || optional >= fields.size() || !fields[optional].minimum)
        return false;
      for (size_t i = 1; i < p.names.size(); ++i) {
        unsigned tags = (optional_tags >> (2 * i)) & 3;
        if (tags == 1 || tags == 2) return false;
      }
    }
    return !fields.empty();
  }

  constexpr bool match(View s, size_t count, Capture* out) const {
    size_t pos = 0, cuts[33];
    cuts[0] = 0;
    size_t j = 1;
    bool omitted = false;
    auto at = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    for (const auto& f : fields) {
      if (j - 1 == optional && pos == s.size()) {
        omitted = true;
        break;
      }
      if (f.excluded >= 0) {
        auto last = std::min(s.size(), s.find(char(f.excluded), pos));
        if (last - pos < f.minimum) return false;
        cuts[j++] = pos = last;
        continue;
      }
      if (s.size() - pos < f.minimum) return false;
      for (auto last = pos + f.minimum; pos < last; ++pos)
        if (!f.table[at(pos)]) return false;
      if (f.loop)
        while (pos < s.size() && f.table[at(pos)]) ++pos;
      cuts[j++] = pos;
    }
    if (end && pos != s.size()) return false;
    if (boundary &&
        ((pos && word(at(pos - 1))) == (pos < s.size() && word(at(pos)))))
      return false;
    if (!out) return true;
    out[0] = s.substr(0, pos);
    for (size_t i = 1; i < count; ++i) {
      if (omitted && (optional_tags & (1u << (2 * i)))) continue;
      auto a = cuts[cut[2 * i]], b = cuts[cut[2 * i + 1]];
      out[i] = s.substr(a, b - a);
    }
    return true;
  }
};

using CaptureChain = BasicChain<false>;

}  // namespace rexc::detail

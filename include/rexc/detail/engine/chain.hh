#pragma once
#include "../base/storage.hh"
#include "../scan/delimited.hh"
#include "run.hh"

namespace rexc::detail {

// An anchored chain of single-byte predicates. Coalesce adjacent
// repetitions and assign capture boundaries to the resulting cuts.
template <bool Frozen>
struct BasicChain {
  struct Field {
    Bits members;
    unsigned minimum = 0;
    bool loop = false;
    int excluded = -1;
    Interval range{Bits{}};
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

  base::conditional_t<Frozen, InlineFields, base::Vec<Field>> fields;
  unsigned char cut[inline_tags]{};
  bool boundary = false, end = false;
  size_t optional = View::npos;
  unsigned optional_tags = 0;

  // A fixed run preceding the first variable field is independent of
  // all following decisions. Two overlapping packets cover 16..32 bytes.
  struct Head {
    unsigned char lo[32]{}, width[32]{};
    unsigned char bytes = 0, skip = 0;

    bool accepts(const char* input) const {
#ifdef REXC_DETAIL_NEON
      auto test = [&](size_t i) {
        auto value = vld1q_u8(reinterpret_cast<const uint8_t*>(input + i));
        return vcleq_u8(vsubq_u8(value, vld1q_u8(lo + i)), vld1q_u8(width + i));
      };
      return vminvq_u8(vandq_u8(test(0), test(bytes - 16))) != 0;
#elif defined(REXC_DETAIL_SSE2)
      auto load = [](const void* p) {
        return _mm_loadu_si128(static_cast<const __m128i*>(p));
      };
      auto excess = [&](size_t i) {
        return _mm_subs_epu8(_mm_sub_epi8(load(input + i), load(lo + i)),
                             load(width + i));
      };
      auto outside = _mm_or_si128(excess(0), excess(bytes - 16));
      return _mm_movemask_epi8(_mm_cmpeq_epi8(outside, _mm_setzero_si128())) ==
             0xffff;
#else
      for (unsigned i = 0; i < bytes; ++i)
        if (unsigned(static_cast<unsigned char>(input[i]) - lo[i]) > width[i])
          return false;
      return true;
#endif
    }
  };

  struct NoHead {};

  [[no_unique_address]] base::conditional_t<Frozen, NoHead, Head> head;

  // Never skip a cut that will be needed to reconstruct a capture, or
  // an optional field that can be absent. Only cut 0 and the final cut
  // of this prefix need to be written at match time.
  void plan_head(size_t tags) {
    auto stop = base::min(fields.size(), optional);
    for (size_t i = 2; i < tags; ++i)
      if (cut[i]) stop = base::min(stop, size_t(cut[i]));
    size_t bytes = 0;
    for (size_t i = 0; i < stop; ++i) {
      const auto& field = fields[i];
      if (field.loop || field.minimum > base::size(head.lo) - bytes) break;
      Interval r(field.members);
      if (r.hi < 0) break;
      base::fill_n(head.lo + bytes, field.minimum, r.lo);
      base::fill_n(head.width + bytes, field.minimum, r.hi - r.lo);
      bytes += field.minimum;
      if (bytes >= 16) {
        head.bytes = static_cast<unsigned char>(bytes);
        head.skip = static_cast<unsigned char>(i + 1);
      }
    }
  }

  constexpr bool build(const auto& p) {
    auto begin = p.code[p.entry];
    if (begin.op != Op::begin || begin.a || p.names.size() > inline_slots ||
        p.names.size() < 2 || !p.min_bytes || p.code.size() > limit)
      return false;
    int pc = begin.b;
    // A delimited record typically has one field per capture plus a
    // separator between consecutive captures.
    if constexpr (!Frozen) fields.reserve(2 * p.names.captures() - 1);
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
        f.range = Interval(p.sets[id]);
        auto inverse = p.sets[id];
        inverse.invert();
        Interval r(inverse);
        if (r.lo == r.hi) f.excluded = r.lo;
      }
      f.members = p.sets[id];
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
    if constexpr (!Frozen) {
      if (p.min_bytes >= 16) plan_head(2 * p.names.size());
    }
    return !fields.empty();
  }

  // The last eight bytes may overlap a previous field. Mask out
  // everything before pos without reading outside the original view.
  static size_t interval_end(View s, size_t pos, Interval range) {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_SSE2)
    if (s.size() - pos < 16 && s.size() >= 8) {
      if (pos == s.size()) return pos;
      const auto last = s.size() - 8;
      const auto width = range.hi - range.lo;
      auto stop = [&](size_t i, unsigned skip) {
#ifdef REXC_DETAIL_NEON
        auto v = vld1_u8(reinterpret_cast<const uint8_t*>(s.data() + i));
        auto excess = vcgt_u8(vsub_u8(v, vdup_n_u8(range.lo)), vdup_n_u8(width));
        auto bits = vget_lane_u64(vreinterpret_u64_u8(excess), 0);
        return i + base::countr_zero(bits & (~uint64_t{0} << (skip * 8))) / 8;
#else
        auto v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(s.data() + i));
        auto excess =
            _mm_subs_epu8(_mm_sub_epi8(v, _mm_set1_epi8(char(range.lo))),
                          _mm_set1_epi8(char(width)));
        auto valid = unsigned(
            _mm_movemask_epi8(_mm_cmpeq_epi8(excess, _mm_setzero_si128())));
        return i + base::countr_one((valid | ((1u << skip) - 1)) & 255u);
#endif
      };
      if (pos < last) {
        auto n = stop(pos, 0);
        if (n != pos + 8) return n;
        pos = n;
      }
      return stop(last, unsigned(pos - last));
    }
#endif
    return base::min(s.size(), next_in<true>(s, pos, range));
  }

  constexpr bool match(View s, size_t count, Capture* out,
                       bool full = false) const {
    size_t pos = 0, cuts[33];
    cuts[0] = 0;
    size_t j = 1;
    bool omitted = false;
    auto at = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    // A required final field must consume the last byte of a full match.
    // A prefix may stop earlier, and optional fields may be absent.
    if ((full || end) && optional == View::npos && !fields.empty()) {
      const auto& last = fields[fields.size() - 1];
      if (last.minimum && (s.empty() || !last.members.has(at(s.size() - 1))))
        return false;
    }
    auto first = fields.begin();
    if constexpr (!Frozen) {
      if (head.bytes) {
        if (s.size() < head.bytes || !head.accepts(s.data())) return false;
        pos = head.bytes;
        cuts[head.skip] = pos;
        first += head.skip;
        j += head.skip;
      }
    }
    for (auto it = first; it != fields.end(); ++it) {
      const auto& f = *it;
      if (j - 1 == optional && pos == s.size()) {
        omitted = true;
        break;
      }
      if (f.excluded >= 0) {
        auto last = base::min(s.size(), s.find(char(f.excluded), pos));
        if (last - pos < f.minimum) return false;
        cuts[j++] = pos = last;
        continue;
      }
      if (s.size() - pos < f.minimum) return false;
      const size_t required = pos + f.minimum;
      if (!f.loop) {
        while (pos < required)
          if (!f.members.has(at(pos++))) return false;
      } else if (!__builtin_is_constant_evaluated() && f.range.hi >= 0) {
        pos = interval_end(s, pos, f.range);
      } else {
        pos = ByteMask{f.members}.run_end(s, pos, s.size());
      }
      if (pos < required) return false;
      cuts[j++] = pos;
    }
    if ((end || full) && pos != s.size()) return false;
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

#pragma once
#include "../base/storage.hh"
#include "../jit/tagged.hh"
#include "../scan/scan.hh"

namespace rexc::detail {

// Match an interval with both endpoints known (anchors or span search).
// A split may take its second choice only when the preferred choice
// provably cannot consume the lookahead. On an ambiguous failure the
// caller runs the ordered machine once. No local backtracking.
struct OnePass {
  struct First {
    Bits bytes;
    bool eof = false;
    unsigned char status = 0;
  };

  base::Vec<First> first;

  struct Run {
    int excluded = -1, delimiter = -1, suffix = -1, second = -1;
    size_t before = 0, after = 0;
  };

  base::Vec<Run> runs;

  // Collapse a negated singleton loop. For a lazy loop followed by a
  // fixed prefix, a second negated loop and a fixed tail, the last byte
  // excluded by the second loop bounds the earliest possible split.
  void accelerate(const Program& p, int pc) {
    auto n = p.code[pc];
    if (n.op != Op::alt && n.op != Op::lazy) return;
    auto body = p.code[n.a];
    if (body.op != Op::byte || body.b != pc) return;
    auto excluded = [&](Node byte) {
      auto set = p.sets[byte.a];
      set.invert();
      Interval range(set);
      return range.lo == range.hi ? range.lo : -1;
    };
    auto& r = runs[pc];
    int x = excluded(body);
    if (x < 0) return;
    if (n.op == Op::alt ||
        Candidate::disjoint(first[n.b].bytes, p.sets[body.a])) {
      r.excluded = x;
      return;
    }
    auto fixed = [&](int i, size_t& count) {
      while (i) {
        auto t = p.code[i];
        if (t.op == Op::byte)
          ++count;
        else if (t.op != Op::save)
          break;
        i = t.b;
      }
      return i;
    };
    int i = n.b;
    while (p.code[i].op == Op::save) i = p.code[i].b;
    if (p.code[i].op != Op::byte) return;
    Interval delim(p.sets[p.code[i].a]);
    if (delim.lo != delim.hi) return;
    r.delimiter = delim.lo;
    r.excluded = x;
    int second = p.code[i].b;
    while (p.code[second].op == Op::save) second = p.code[second].b;
    if (p.code[second].op == Op::byte) {
      Interval byte(p.sets[p.code[second].a]);
      if (byte.lo == byte.hi) r.second = byte.lo;
    }
    int next = fixed(i, r.before);
    auto loop = p.code[next];
    if (loop.op != Op::alt && loop.op != Op::lazy) return;
    auto child = p.code[loop.a];
    if (child.op != Op::byte || child.b != next) return;
    int tail = fixed(loop.b, r.after);
    if (!tail || p.code[tail].op == Op::end) r.suffix = excluded(child);
  }

  base::Box<Tagged> native;
  bool anchored = false, speculative = false;

  bool build(const Program& p, bool whole = true, bool jit = false) {
    auto head = p.code[p.entry];
    anchored = whole;
    if ((whole && (head.op != Op::begin || head.a || !head.b)) ||
        p.names.size() < 2 || p.names.size() > Names::compact ||
        p.code.size() > limit)
      return false;
    // The tagged emitter independently proves a complete, deterministic
    // chain. A successful kernel never consults the portable lookahead
    // or run tables. Keep the latter for unsupported or unavailable JITs.
#ifdef REXC_DETAIL_NATIVE
    if (jit && whole) {
      native = Tagged::anchored(p, false);
      if (native) return true;
    }
#else
    (void)jit;
#endif
    first.resize(p.code.size());
    first[0].eof = true;
    first[0].status = 2;
    // Only epsilon dependencies need sorting. Reject nullable cycles,
    // including those hidden behind a series of saves and branches.
    auto visit = [&](auto&& self, int i) -> bool {
      auto& f = first[i];
      if (f.status) return f.status == 2;
      f.status = 1;
      auto n = p.code[i];
      if (n.op == Op::end) {
        if (!whole || n.b || n.a) return false;
        f.eof = true;
      } else if (whole && !n.b)
        return false;
      else if (n.op == Op::byte)
        f.bytes = p.sets[n.a];
      else if (n.op == Op::save) {
        if (!self(self, n.b)) return false;
        f = first[n.b];
      } else if (n.op == Op::alt || n.op == Op::lazy) {
        if ((whole && !n.a) || !self(self, n.a) || !self(self, n.b))
          return false;
        const auto& a = first[n.a];
        f = first[n.b];
        speculative |=
            (a.eof && f.eof) || !Candidate::disjoint(a.bytes, f.bytes);
        for (int j = 0; j < 4; ++j) f.bytes.words[j] |= a.bytes.words[j];
        f.eof |= a.eof;
      } else
        return false;
      f.status = 2;
      return true;
    };
    // A leading star emits the split before its body. Instructions beyond
    // entry still need lookahead, including splits after a consuming edge.
    const int end = int(p.code.size());
    for (int i = 1; i < end; ++i) {
      if (whole && i == p.entry) continue;  // The caller handles the anchor.
      if (!visit(visit, i)) return false;
    }
    runs.resize(p.code.size());
    for (int i = 1; i < end; ++i) accelerate(p, i);
    return true;
  }

  template <bool TaggedOutput = true>
  bool match(const Program& p, View s, Capture* out,
             unsigned char* offsets = nullptr) const {
    size_t tags[2 * Names::compact];
    if (native) {
      if (!native->match(s, tags)) return false;
    } else {
      if constexpr (TaggedOutput)
        base::fill_n(tags, 2 * p.names.size(), View::npos);
      size_t pos = 0;
      int bounded = -1;
      int pc = anchored ? p.code[p.entry].b : p.entry;
      while (pc) {
        auto n = p.code[pc];
        if (n.op == Op::byte) {
          if (pos == s.size() ||
              !p.sets[n.a].has(static_cast<unsigned char>(s[pos])))
            return false;
          ++pos;
        } else if (n.op == Op::save) {
          if constexpr (TaggedOutput) tags[n.a] = pos;
        } else if (n.op == Op::alt || n.op == Op::lazy) {
          const auto& r = runs[pc];
          if (r.excluded >= 0) {
            if (r.delimiter < 0) {
              pos = base::min(s.size(), s.find(char(r.excluded), pos));
              pc = n.b;
              continue;
            }
            size_t from = pos;
            if (r.suffix >= 0 && bounded != pc && r.after < s.size()) {
              bounded = pc;
              auto prefix = s.substr(0, s.size() - r.after);
#ifdef REXC_DETAIL_NEON
              auto key = vdupq_n_u8(r.suffix);
              while (prefix.size() >= 32) {
                auto ptr = reinterpret_cast<const uint8_t*>(prefix.data() +
                                                            prefix.size() - 32);
                auto hi = vceqq_u8(vld1q_u8(ptr + 16), key);
                auto lo = vceqq_u8(vld1q_u8(ptr), key);
                if (vmaxvq_u8(vorrq_u8(lo, hi))) break;
                prefix.remove_suffix(32);
              }
              if (prefix.size() >= 16)
                prefix.remove_suffix(ByteBlock::skip<true>(
                    prefix.data() + prefix.size() - 16, r.suffix));
#elif defined(REXC_DETAIL_AVX2)
              constexpr auto width = ByteBlock::width;
              // rfind examines the full remaining prefix. Leave it less
              // than one packet, even when the loop starts late in s.
              while (prefix.size() >= width) {
                auto block = prefix.data() + prefix.size() - width;
                auto skip = ByteBlock::skip<true>(block, r.suffix);
                prefix.remove_suffix(skip);
                if (skip != width) break;
              }
#endif
              auto last = prefix.rfind(char(r.suffix));
              if (last != View::npos && last >= r.before)
                from = base::max(pos, last + 1 - r.before);
            }
            // A common first byte (often a space) can cause many
            // failed exits. Locate both bytes before leaving the loop.
            if (r.second >= 0) {
              if (from >= s.size()) return false;
              auto at = s.find(char(r.second), from + 1);
              while (at != View::npos && s[at - 1] != char(r.delimiter))
                at = s.find(char(r.second), at + 1);
              if (at == View::npos ||
                  s.substr(pos, at - 1 - pos).find(char(r.excluded)) !=
                      View::npos)
                return false;
              pos = at - 1;
              pc = n.b;
              continue;
            }
            auto at = s.find(char(r.delimiter), from);
            if (at == View::npos ||
                s.substr(pos, at - pos).find(char(r.excluded)) != View::npos)
              return false;
            pos = at;
          }
          bool lazy = n.op == Op::lazy;
          int preferred = lazy ? n.b : n.a;
          auto& f = first[preferred];
          bool take = pos == s.size()
                          ? f.eof
                          : f.bytes.has(static_cast<unsigned char>(s[pos]));
          // A lazy delimiter may span more than one byte, with saves
          // between the loop and the literal. Reject false first bytes.
          if (take && lazy && speculative) {
            int next = preferred;
            while (p.code[next].op == Op::save) next = p.code[next].b;
            if (p.code[next].op == Op::byte) {
              auto& after = first[p.code[next].b];
              take =
                  pos + 1 == s.size()
                      ? after.eof
                      : after.bytes.has(static_cast<unsigned char>(s[pos + 1]));
            }
          }
          pc = take ? preferred : (lazy ? n.a : n.b);
          continue;
        }
        pc = n.b;
      }
      if (pos != s.size()) return false;
    }
    if constexpr (!TaggedOutput) return true;
    out[0] = s;
    if (offsets) {
      // The caller reserves 255 as the non-participation marker.
      for (size_t i = 2; i < p.names.size() * 2; ++i)
        offsets[i] = static_cast<unsigned char>(tags[i]);
      return true;
    }
    for (size_t i = 1; i < p.names.size(); ++i)
      if (tags[i * 2] != View::npos)
        out[i] = s.substr(tags[2 * i], tags[2 * i + 1] - tags[2 * i]);
    return true;
  }
};

}  // namespace rexc::detail

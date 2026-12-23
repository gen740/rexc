#pragma once
#include "../base/util.hh"
#include "scan.hh"

namespace rexc::detail {

// Two projected columns are enough to reject most starts in an
// alternation. Each lane holds up to eight branch buckets. Folding to
// five bits and sharing buckets may only add candidates. A caller must
// verify the complete alternative, including case and all high bytes.
struct HeadPairs {
  uint8_t mask[3][32]{};
  unsigned gap = 0, extra = 0;

  constexpr void add(unsigned branch, unsigned column, unsigned byte) {
    mask[column][byte & 31] |= 1u << (branch % 8);
  }

  template <class Confirm>
  size_t next(View text, size_t pos, Confirm confirm,
              [[maybe_unused]] int initial = -1) const {
    if (pos >= text.size() || text.size() - pos <= gap) return View::npos;
    const auto end = text.size() - gap;
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
#ifdef REXC_DETAIL_NEON
    auto left = vld1q_u8_x2(mask[0]), right = vld1q_u8_x2(mask[1]),
         other = vld1q_u8_x2(mask[2]);
    auto probe = [&](const uint8_t* p) {
      auto project = [](const uint8_t* x) {
        return vandq_u8(vld1q_u8(x), vdupq_n_u8(31));
      };
      auto lanes = vandq_u8(vqtbl2q_u8(left, project(p)),
                            vqtbl2q_u8(right, project(p + gap)));
      if (extra) lanes &= vqtbl2q_u8(other, project(p + extra));
      return lanes;
    };
#else
    auto column = [&](const char* p, int col) {
      auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      auto index = _mm256_and_si256(x, _mm256_set1_epi8(15));
      auto part = [&](int offset) {
        auto table = _mm_loadu_si128(
            reinterpret_cast<const __m128i*>(mask[col] + offset));
        return _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(table), index);
      };
      return _mm256_blendv_epi8(part(0), part(16), _mm256_slli_epi16(x, 3));
    };
#endif
    for (; text.size() - pos >= 32 + base::max(extra, gap); pos += 32) {
#ifdef REXC_DETAIL_NEON
      auto p = reinterpret_cast<const uint8_t*>(text.data() + pos);
      auto a = probe(p), b = probe(p + 16);
      if (!vmaxvq_u8(a | b)) continue;
      auto bits = ByteMask::pack(vtstq_u8(a, a), vtstq_u8(b, b));
#else
      auto p = text.data() + pos;
      // A shared initial accepts every branch or none. One exact
      // comparison replaces the two shuffles and blend for this column.
      auto first =
          initial < 0
              ? column(p, 0)
              : _mm256_cmpeq_epi8(
                    _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)),
                    _mm256_set1_epi8(char(initial)));
      auto lanes = _mm256_and_si256(first, column(p + gap, 1));
      if (extra) lanes = _mm256_and_si256(lanes, column(p + extra, 2));
      auto bits = ~unsigned(_mm256_movemask_epi8(
          _mm256_cmpeq_epi8(lanes, _mm256_setzero_si256())));
#endif
      for (; bits; bits &= bits - 1) {
        auto at = pos + base::countr_zero(bits);
        if (confirm(at)) return at;
      }
    }
#endif
    for (; pos < end; ++pos)
      if ((mask[0][text[pos] & 31] & mask[1][text[pos + gap] & 31]) &&
          confirm(pos))
        return pos;
    return View::npos;
  }
};

// A conservative epsilon closure ignores assertions and capture tags.
// Every possible first byte must appear before a filter can be used.
struct ByteHeads {
  HeadPairs pairs;
  Bits instructions;
  Starts keys;
  Interval range{Bits{}};
  int leading = -1;
  bool boundary = false;

  template <class Test>
  static bool any(const Bits& instructions, Test test) {
    for (int k = 0; k < 4; ++k)
      for (auto w = instructions.words[k]; w; w &= w - 1)
        if (test(k * 64 + base::countr_zero(w))) return true;
    return false;
  }

  template <class Test>
  bool any(Test test) const {
    return any(instructions, test);
  }

  // Bit zero denotes an accepting path. A nullable frontier cannot
  // constrain the next byte, even when other paths consume it.
  static Bits closure(const Program& p, Bits seeds) {
    Bits visited, result;
    uint8_t queue[limit];
    int used = 0;
    auto add = [&](int pc) {
      if (visited.has(pc)) return;
      visited.set(pc);
      queue[used++] = static_cast<uint8_t>(pc);
    };
    any(seeds, [&](int pc) {
      add(pc);
      return false;
    });
    for (int i = 0; i < used; ++i) {
      int pc = queue[i];
      auto n = p.code[pc];
      if (n.op == Op::byte || n.op == Op::accept)
        result.set(pc);
      else {
        if (n.op == Op::alt || n.op == Op::lazy) add(n.a);
        add(n.b);
      }
    }
    return result;
  }

  // Project the next two mandatory byte positions, ignoring tags and
  // assertions. Once any path can accept, later bytes are unconstrained.
  static unsigned project(const Program& p, int pc, Bits& first, Bits& second) {
    Bits frontier;
    frontier.set(pc);
    unsigned width = 0;
    for (auto column : base::Array{&first, &second}) {
      auto bytes = closure(p, frontier);
      if (bytes.has(0)) break;
      frontier = {};
      any(bytes, [&](int at) {
        auto n = p.code[at];
        for (int j = 0; j < 4; ++j) column->words[j] |= p.sets[n.a].words[j];
        frontier.set(n.b);
        return false;
      });
      ++width;
    }
    return width;
  }

  void build(const Program& p, bool simple) {
    Bits entry, first;
    int at = p.entry;
    while (p.code[at].op == Op::save) at = p.code[at].b;
    auto n = p.code[at];
    if (n.op == Op::alt || n.op == Op::lazy) {
      auto body = p.code[n.a];
      if (body.op == Op::byte && body.b == at) {
        // A leading class loop may be empty. Filter on its required
        // continuation and recover the earliest possible loop start.
        leading = body.a;
        at = n.b;
      }
    }
    while (p.code[at].op == Op::save) at = p.code[at].b;
    boundary = p.code[at].op == Op::boundary;
    entry.set(at);
    instructions = closure(p, entry);
    if (instructions.has(0)) return;
    unsigned width = 8, branches = 0;
    any([&](int pc) {
      auto n = p.code[pc];
      ++branches;
      for (int k = 0; k < 4; ++k) first.words[k] |= p.sets[n.a].words[k];
      unsigned length = 0;
      while (n.op == Op::byte && length < width) {
        ++length;
        n = p.code[n.b];
      }
      width = length;
      return false;
    });
    if (width >= 2 && branches > 1) {
      unsigned bucket = 0;
      unsigned char groups[32]{};
      bool longer = any([&](int pc) {
        for (unsigned i = 0; i < width; ++i) pc = p.code[pc].b;
        return p.code[pc].op == Op::byte;
      });
      pairs.extra = longer ? width : width > 2 ? 1 : 0;
      bool broad = any([&](int pc) {
        auto first_pc = pc;
        unsigned branch = bucket;
        if (branches > 8) {
          for (auto bits : p.sets[p.code[pc].a].words)
            if (bits) {
              auto& group = groups[base::countr_zero(bits) & 31];
              if (!group) group = 1 + (bucket++ % 8);
              branch = group - 1;
              break;
            }
        } else
          ++bucket;
        for (unsigned j = 1; j < width; ++j) pc = p.code[pc].b;
        auto third = longer ? p.code[pc].b : p.code[first_pc].b;
        for (unsigned col = 0; col < (pairs.extra ? 3u : 2u); ++col) {
          auto n = p.code[col == 2 ? third : col ? pc : first_pc];
          if (n.op != Op::byte) {
            // Shorter branches impose no constraint at this position.
            for (unsigned i = 0; i < 32; ++i) pairs.add(branch, col, i);
            continue;
          }
          const auto& set = p.sets[n.a];
          unsigned count = 0;
          for (int k = 0; k < 4; ++k)
            for (auto w = set.words[k]; w; w &= w - 1) {
              if (++count > 8) return true;
              pairs.add(branch, col, k * 64 + base::countr_zero(w));
            }
        }
        return false;
      });
      if (!broad) {
        pairs.gap = width - 1;
        keys = Starts(first);
        return;
      }
    }
    if (simple) {
      keys = Starts(first);
      range = Interval(first);
    }
  }

  // Keep the branch walker out of the vector loop. Inlining it can
  // force the lookup tables to be spilled even on candidate-free blocks.
  [[gnu::noinline]] bool confirm(const Program& p, View text, size_t at) const {
    auto cut = [&](size_t i) {
      return (i && word(static_cast<unsigned char>(text[i - 1]))) !=
             (i < text.size() && word(static_cast<unsigned char>(text[i])));
    };
    if (boundary && !cut(at)) return false;
    return any([&](int pc) {
      auto i = at;
      for (unsigned j = 0; j < 16; ++j) {
        auto n = p.code[pc];
        if (n.op == Op::byte) {
          if (i == text.size() ||
              !p.sets[n.a].has(static_cast<unsigned char>(text[i])))
            return false;
          ++i;
        } else if (n.op == Op::boundary) {
          if (!cut(i)) return false;
        } else if (n.op != Op::save)
          break;
        pc = n.b;
      }
      return true;
    });
  }

  size_t probe(const Program& p, View text, size_t pos) const {
    if (pairs.gap && keys.a >= 0 && keys.b < 0 && text.size() - pos < 64) {
      pos = text.find(char(keys.a), pos);
      if (pos == View::npos) return pos;
    }
    if (pairs.gap)
      return pairs.next(text, pos,
                        [&](size_t at) { return confirm(p, text, at); });
    if (keys.a >= 0) return keys.next(text, pos);
    if (range.hi >= 0 && range.hi - range.lo <= 63)
      return next_in(text, pos, range);
    return pos;
  }

  size_t next(const Program& p, View text, size_t pos) const {
    auto at = probe(p, text, pos);
    if (leading >= 0 && at != View::npos)
      while (at > pos &&
             p.sets[leading].has(static_cast<unsigned char>(text[at - 1])))
        --at;
    return at;
  }
};

}  // namespace rexc::detail

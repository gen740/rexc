#pragma once
#include "../engine/run.hh"
#include "byte_heads.hh"
#include "scan_literal.hh"

namespace rexc::detail {

// A mandatory byte and its neighbours can disprove a search without
// entering the unanchored automaton. Keep this independent of captures.
// Only compact byte programs use this filter.
struct ByteWitness {
  ByteHeads heads;
  int initial = -1, prefix_byte = -1;
  unsigned skip = 0;
  int byte = -1, second = -1;
  int before = -1;
  std::uint8_t ids[8]{};
  unsigned gap = 0, count = 0;
  Bits choices, alphabet, final;
  Starts penultimate;
  unsigned width = 0, spacing = 0, nearest = 0;
  unsigned branch = 0;
  bool unbounded = false, optional = false, ending = false;
  bool assertions = false;
  bool leading_run = false;
  bool leading_choices = false;
  unsigned fixed = 0;

  // Independent columns admit cross-branch combinations. For a small
  // alternation retain the first few byte predicates together per path.
  // Stop at an optional suffix, a loop or the width limit. An unbounded
  // prefix is useful only if its entire class excludes the marker.
  struct Continuation {
    struct Path {
      std::uint8_t ids[8]{};
      unsigned char length = 0, end = 0;

      bool possible(const Program& p, View text, size_t pos) const {
        if (text.size() - pos < length) return false;
        for (unsigned i = 0; i < length; ++i)
          if (!p.sets[ids[i]].has(static_cast<unsigned char>(text[pos + i])))
            return false;
        pos += length;
        return !end || pos == text.size() || (end == 2 && text[pos] == '\n');
      }
    };

    Path paths[8];
    int run = -1;
    unsigned count = 0;
    bool overlaps = false;
    Bits exits;

    void build(const Program& p, int pc, int marker) {
      auto split = p.code[pc];
      if (split.a >= pc) {
        auto body = p.code[split.a];
        if (body.op != Op::byte || body.b != pc) return;
        overlaps = p.sets[body.a].has(marker);
        run = body.a;
        pc = split.b;
      }
      // Both limits apply while expanding, including shared suffixes.
      unsigned budget = 64;
      auto visit = [&](auto&& self, int pc, Path path) -> bool {
        while (pc && path.length < std::size(path.ids)) {
          if (!budget) return false;
          --budget;
          auto n = p.code[pc];
          if (n.op == Op::byte)
            path.ids[path.length++] = static_cast<std::uint8_t>(n.a);
          else if (n.op == Op::end) {
            path.end = n.a ? 2 : 1;
            break;
          } else if (n.op == Op::alt || n.op == Op::lazy) {
            if (n.a >= pc || !n.b) break;
            auto extra = p.code[n.a];
            if (extra.op == Op::byte && extra.b == n.b) break;
            if (!self(self, n.a, path)) return false;
          }
          pc = n.b;
        }
        if (path.length < 2 || count == std::size(paths)) return false;
        paths[count++] = path;
        return true;
      };
      if (!visit(visit, pc, {})) count = 0;
      if (overlaps)
        for (unsigned i = 0; i < count; ++i)
          for (int k = 0; k < 4; ++k)
            exits.words[k] |= p.sets[paths[i].ids[0]].words[k];
    }

    // Overlapping runs cannot be rescanned once per marker. For a
    // single Boolean query, reject if no possible exit occurs anywhere.
    bool has_exit(View text, size_t pos) const {
      for (; text.size() - pos >= 32; pos += 32)
        if (ByteMask{exits}.mask(text.data() + pos)) return true;
      for (; pos < text.size(); ++pos)
        if (exits.has(static_cast<unsigned char>(text[pos]))) return true;
      return false;
    }

    bool possible(const Program& p, View text, size_t pos) const {
      // Test every viable exit, including zero trips. The class excludes
      // the marker, so runs end before the next marker (apart from the
      // bounded fixed prefix). Total lookahead stays linear.
      for (; text.size() - pos >= 2; ++pos) {
        for (unsigned i = 0; i < count; ++i)
          if (paths[i].possible(p, text, pos)) return true;
        if (run < 0 || !p.sets[run].has(static_cast<unsigned char>(text[pos])))
          break;
      }
      return false;
    }
  } continuation;

  static bool narrow(const Bits& set) {
    unsigned count = 0;
    for (auto bits : set.words) count += std::popcount(bits);
    return count && count <= 8;
  }

  // When alternatives share no literal, project the last two positions
  // onto byte classes. A cross-product is conservative. A surviving
  // pair still needs the ordinary ordered verifier.
  void endings(const Program& p) {
    if (p.min_bytes < 2) return;
    constexpr unsigned empty = 1, one = 2;
    unsigned char reach[limit];
    reach[0] = empty;
    auto include = [](Bits& into, const Bits& from) {
      for (int i = 0; i < 4; ++i) into.words[i] |= from.words[i];
    };
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      auto next = reach[n.b];
      if (n.op == Op::byte) {
        ++width;
        const auto& set = p.sets[n.a];
        include(alphabet, set);
        if (next & empty) include(final, set);
        if (next & one) include(choices, set);
        next = next & empty ? one : 0;
      } else if (n.op == Op::alt || n.op == Op::lazy) {
        if (n.a < i) {
          next |= reach[n.a];
        } else {
          // A loop whose exit can immediately accept may itself
          // contribute the last byte. Leave it to the main engine.
          if (next & empty) return;
          unbounded = true;
        }
      }
      reach[i] = next;
    }
    ending = !reach[p.entry] && narrow(choices) && narrow(final);
    if (ending) penultimate = Starts(choices);
  }

  void prefix(const Program& p, int marker) {
    // A Boolean search can start at the earliest possible exit of X*.
    // For spans, prefer the row engine to walking a long prefix twice.
    auto head = p.code[p.entry];
    if (p.names.size() == 1 && (head.op == Op::alt || head.op == Op::lazy)) {
      auto body = p.code[head.a];
      if (body.op == Op::byte && body.b == p.entry) {
        int pc = head.b;
        while (pc != marker && p.code[pc].op == Op::byte) {
          pc = p.code[pc].b;
          ++fixed;
        }
        leading_run = pc == marker;
      }
    }
    // Collect exactly the byte predicates reachable before the first
    // mandatory instruction. With no back edge, their number also
    // bounds the prefix length. Reuse the small-program limit.
    bool queued[limit]{};
    unsigned char queue[limit];
    int count = 0;
    auto add = [&](int pc) {
      if (pc && pc != marker && !queued[pc]) {
        queued[pc] = true;
        queue[count++] = static_cast<unsigned char>(pc);
      }
    };
    add(p.entry);
    for (int i = 0; i < count; ++i) {
      auto pc = queue[i];
      auto n = p.code[pc];
      if (n.op == Op::byte) {
        ++width;
        for (int k = 0; k < 4; ++k) alphabet.words[k] |= p.sets[n.a].words[k];
      }
      if (n.op == Op::alt || n.op == Op::lazy) {
        unbounded |= n.a >= pc;
        add(n.a);
      }
      add(n.b);
    }
    // Existence alone may begin at the marker if an unconditional
    // epsilon path reaches it. An assertion must keep its left context.
    for (int pc = p.entry; pc != marker; pc = p.code[pc].b) {
      auto op = p.code[pc].op;
      if (op != Op::alt && op != Op::lazy && op != Op::save) return;
    }
    optional = true;
  }

  void build(const Program& p) {
    if (!p.min_bytes || p.straight || p.code.empty() || p.code.size() > limit ||
        p.sets.size() > 256)
      return;
    // A leading literal can restart a sparse scan more cheaply than
    // repeatedly inspecting the same interior delimiter.
    int pc = p.entry;
    for (unsigned i = 0; i < 8 && p.code[pc].op == Op::byte; ++i) {
      Interval r(p.sets[p.code[pc].a]);
      if (r.lo != r.hi) break;
      if (!i)
        initial = r.lo;
      else if (prefix_byte < 0 ||
               (letter_rank(r.lo) >= 0 &&
                (letter_rank(prefix_byte) < 0 ||
                 letter_rank(r.lo) < letter_rank(prefix_byte)))) {
        skip = i;
        prefix_byte = r.lo;
      }
      pc = p.code[pc].b;
    }
    // head[i] is the next byte instruction common to every path to
    // accept. Intersect the two chains at a split. The only back edges
    // enter optional loop bodies, whose exits are always on edge b.
    int head[limit];
    head[0] = 0;
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      if (n.b >= i) return;
      assertions |= n.op == Op::begin || n.op == Op::end || n.op == Op::boundary;
      int pc = head[n.b];
      if ((n.op == Op::alt || n.op == Op::lazy) && n.a < i) {
        int other = head[n.a];
        while (pc != other) {
          auto& later = pc > other ? pc : other;
          later = head[p.code[later].b];
        }
      }
      head[i] = n.op == Op::byte ? i : pc;
    }
    int marker = 0, best = 256;
    bool ending_anchor = p.code.size() > 1 && p.code[1].op == Op::end;
    for (int i = head[p.entry]; i; i = head[p.code[i].b]) {
      Interval r(p.sets[p.code[i].a]);
      if (r.lo != r.hi) continue;
      int rank = r.lo == ' ' ? 32 : letter_rank(r.lo);
      // Repeated delimiters often precede different fields. A later
      // occurrence carries more left context for both adjacent tests.
      // For an anchored end, a late marker can reject a whole line at
      // once even if many lines have the same required opening token.
      if (rank < best || (rank == best && (r.lo == byte || ending_anchor))) {
        byte = r.lo;
        marker = i;
        best = rank;
      }
    }
    if (!marker) {
      endings(p);
      heads.build(p, !ending);
      if (heads.pairs.gap) ending = false;
      return;
    }
    // When the same delimiter is mandatory twice, bound the distance
    // between the two occurrences over every path through the DAG.
    // A loop, a bypass or a wide gap disables the extra filter.
    int previous = 0;
    for (int j = head[p.entry]; j != marker; j = head[p.code[j].b]) {
      Interval value(p.sets[p.code[j].a]);
      if (value.lo == byte && value.hi == byte) previous = j;
    }
    if (previous) {
      unsigned distance[limit], shortest[limit];
      distance[marker] = shortest[marker] = 0;
      for (int j = marker + 1; j <= previous; ++j) {
        auto n = p.code[j];
        auto length = [&](int dest) {
          return dest >= marker && dest < j ? distance[dest] : 9u;
        };
        distance[j] = length(n.b) + (n.op == Op::byte);
        shortest[j] = n.b >= marker ? shortest[n.b] + (n.op == Op::byte) : 0;
        if (n.op == Op::alt || n.op == Op::lazy) {
          distance[j] = std::max(distance[j], length(n.a));
          if (n.a >= marker && n.a < j)
            shortest[j] = std::min(shortest[j], shortest[n.a]);
        }
      }
      if (distance[previous] <= 8) {
        spacing = distance[previous];
        nearest = shortest[previous];
      }
    }
    if (p.code[p.entry].op != Op::byte) heads.build(p, false);
    prefix(p, marker);
    // A compulsory literal after a variable-length run often has a
    // single possible predecessor class, even at a join.
    bool reaches[limit];
    reaches[0] = false;
    bool mixed = false;
    for (int i = 1; i < int(p.code.size()); ++i) {
      auto n = p.code[i];
      if (n.op == Op::byte) {
        if (reaches[n.b]) {
          mixed |= before >= 0 && before != n.a;
          before = n.a;
        }
        reaches[i] = i == marker;
      } else {
        reaches[i] = reaches[n.b] || ((n.op == Op::alt || n.op == Op::lazy) &&
                                      n.a < i && reaches[n.a]);
      }
    }
    if (mixed || reaches[p.entry]) before = -1;
    pc = p.code[marker].b;
    while (pc && count < std::size(ids)) {
      auto n = p.code[pc];
      if (n.op == Op::alt || n.op == Op::lazy) break;
      if (n.op == Op::byte) {
        ids[count++] = static_cast<std::uint8_t>(n.a);
        Interval r(p.sets[n.a]);
        if (r.lo == r.hi &&
            (second < 0 || letter_rank(r.lo) < letter_rank(second))) {
          gap = count;
          second = r.lo;
        }
      }
      pc = n.b;
    }
    if (pc && (p.code[pc].op == Op::alt || p.code[pc].op == Op::lazy)) {
      branch = ByteHeads::project(p, pc, choices, final);
      if (branch == 2) continuation.build(p, pc, byte);
      leading_choices = !count && !width && continuation.count &&
                        continuation.run < 0 && narrow(choices);
    }
  }

  static size_t run_start(View text, size_t i, size_t lo, const Bits& set) {
    while (i > lo && set.has(static_cast<unsigned char>(text[i - 1]))) {
      if (i - lo < 32) {
        --i;
      } else {
        auto bits = ByteMask{set}.mask(text.data() + i - 32);
        i -= std::countl_one(bits);
        if (bits != ~0u) break;
      }
    }
    return i;
  }

  // A surviving marker may precede the one used by the true match.
  // Walk back only to the first byte that cannot occur in its prefix.
  size_t rewind(View text, size_t i, bool existence) const {
    if (!width || (existence && optional)) return i;
    size_t lo = !unbounded && i > width ? i - width : 0;
    return run_start(text, i, lo, alphabet);
  }

  size_t candidate(const Program& p, View text, bool existence) const {
    auto pos = interior(p, text, existence);
    if (pos == View::npos) return pos;
    return heads.next(p, text, pos);
  }

  bool sparse(const Program& p) const {
    // Repeated failed probes must not rewind the same class loop.
    if (spacing && !unbounded) return true;
    if (heads.leading >= 0) return false;
    auto head = p.code[p.entry];
    if (head.op == Op::begin && head.a) return true;
    if (skip || heads.keys.a >= 0 || heads.pairs.gap ||
        (heads.range.hi >= 0 && heads.range.hi - heads.range.lo < 32))
      return true;
    return byte >= 0 && !unbounded && width <= 16;
  }

  size_t restart(const Program& p, View text, size_t pos) const {
    if (spacing && !unbounded) return separated(text, pos);
    auto head = p.code[p.entry];
    if (head.op == Op::begin && head.a) {
      if (!pos || text[pos - 1] == '\n') return pos;
      auto lf = scan_pair<true>(text, pos, text.size() - 1, '\n', '\n');
      return lf == View::npos ? lf : lf + 1;
    }
    if (skip) {
      if (text.size() - pos <= skip) return View::npos;
      return scan_pair<false>(text, pos, text.size() - skip - 1, initial,
                              prefix_byte, skip);
    }
    if (heads.keys.a >= 0 || heads.pairs.gap || heads.range.hi >= 0)
      return heads.next(p, text, pos);
    auto next = candidate(p, text.substr(pos), false);
    return next == View::npos ? next : pos + next;
  }

  // Search for both required delimiters in one packet. Retain enough
  // overlap that a pair straddling the packet is tested on the next step.
  size_t separated(View text, size_t start) const {
    auto tail = text.substr(start);
    size_t i = 0;
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
    for (; tail.size() - i >= 32; i += 32 - spacing) {
#ifdef REXC_DETAIL_AVX2
      auto p = reinterpret_cast<const __m256i*>(tail.data() + i);
      unsigned hits = _mm256_movemask_epi8(
          _mm256_cmpeq_epi8(_mm256_loadu_si256(p), _mm256_set1_epi8(byte)));
#else
      auto p = reinterpret_cast<const std::uint8_t*>(tail.data() + i);
      auto key = vdupq_n_u8(byte);
      auto lo = vceqq_u8(vld1q_u8(p), key);
      auto hi = vceqq_u8(vld1q_u8(p + 16), key);
      if (!vmaxvq_u8(vorrq_u8(lo, hi))) continue;
      unsigned hits = ByteMask::pack(lo, hi);
#endif
      if (!(hits & (hits - 1))) continue;
      unsigned ends = 0;
      for (auto d = nearest; d <= spacing; ++d) ends |= hits << d;
      if (auto pairs = hits & ends)
        return start + rewind(tail, i + std::countr_zero(pairs), false);
    }
#endif
    for (auto j = i + nearest; j < tail.size(); ++j) {
      if (tail[j] != char(byte)) continue;
      for (auto d = nearest; d <= spacing && d <= j; ++d)
        if (tail[j - d] == char(byte)) return start + rewind(tail, j, false);
    }
    return View::npos;
  }

  size_t interior(const Program& p, View text, bool existence) const {
    if (ending) {
      size_t i = 0;
      if (penultimate.a >= 0) {
        // A one- or two-byte set skips a sparse block more cheaply
        // than two bitmap lookups. Switch once the keys prove common.
        for (int tries = 0; tries < 2; ++tries) {
          i = penultimate.next(text, i);
          if (i == View::npos || i + 1 == text.size()) return View::npos;
          if (final.has(static_cast<unsigned char>(text[i + 1])))
            return rewind(text, i, existence);
          ++i;
        }
        i = penultimate.next_with(text, i, text.size() - 1, final, 1);
        return i == View::npos ? i : rewind(text, i, existence);
      }
      for (; text.size() - i > 32; i += 32) {
        auto ptr = text.data() + i;
#ifdef REXC_DETAIL_NEON
        // Intersect on vector lanes before reducing or packing.
        auto possible = [&](const char* p) {
          return ByteMask{choices}.lanes(p) & ByteMask{final}.lanes(p + 1);
        };
        auto lo = possible(ptr), hi = possible(ptr + 16);
        if (!vmaxvq_u8(lo | hi)) continue;
        auto mask = ByteMask::pack(lo, hi);
#else
        auto mask = ByteMask{choices}.mask(ptr) & ByteMask{final}.mask(ptr + 1);
#endif
        if (mask) return rewind(text, i + std::countr_zero(mask), existence);
      }
      for (; text.size() - i >= 2; ++i)
        if (choices.has(static_cast<unsigned char>(text[i])) &&
            final.has(static_cast<unsigned char>(text[i + 1])))
          return rewind(text, i, existence);
      return View::npos;
    }
    if (byte < 0) return 0;
    if (spacing && !unbounded) return separated(text, 0);
    size_t end = text.size() - std::min(text.size(), size_t(count + branch));
    auto keys = text.substr(0, end);
    size_t i = before >= 0;
    // An unbounded prefix needs only one initial seek. For short,
    // bounded prefixes keep adjacent pairs together on each restart.
    if ((gap >= 4 || (gap && unbounded)) && i < end) {
      i = sparse_byte(text.substr(gap, end), i, char(second));
      if (i == View::npos) return i;
    }
    Starts marker;
    marker.a = byte;
    // For common loop exits the dense Boolean counter and the
    // period-aware span engine can avoid inspecting each delimiter.
    bool confirm = continuation.count && !continuation.overlaps &&
                   (continuation.run < 0 ||
                    (existence ? continuation.count > 1 : !prefix_period(text)));
    const Bits* neighbor = nullptr;
    int distance = 0;
    for (; i < end; ++i) {
      auto start = i;
      if (neighbor)
        i = marker.next_with(text, i, end, *neighbor, distance);
      else
        i = gap ? scan_pair<false>(text, i, end - 1, byte, second, gap)
                : sparse_byte(keys, i, char(byte));
      if (i == View::npos) return i;
      auto get = [&](size_t at) { return static_cast<unsigned char>(text[at]); };
      // A near miss identifies a predicate that was more selective
      // than the marker. Check that pair together on the next block.
      if (before >= 0 && !p.sets[before].has(get(i - 1))) {
        neighbor = &p.sets[before];
        distance = -1;
      } else if (branch == 2 && !final.has(get(i + count + 2))) {
        neighbor = &final;
        distance = count + 2;
      } else if (branch && !choices.has(get(i + count + 1))) {
        neighbor = &choices;
        distance = count + 1;
      } else {
        unsigned j = 0;
        while (j < count && p.sets[ids[j]].has(get(i + 1 + j))) ++j;
        if (j == count) {
          if (confirm && !continuation.possible(p, text, i + count + 1))
            continue;
          if (leading_run) {
            if (existence) return i > fixed ? i - fixed : 0;
            if (!assertions && p.code.size() <= 64) return 0;
          }
          return rewind(text, i, existence);
        }
        neighbor = &p.sets[ids[j]];
        distance = j + 1;
      }
      if (leading_choices) {
        neighbor = &choices;
        distance = 1;
      } else if (i - start > 128) {
        neighbor = nullptr;
      }
    }
    return View::npos;
  }
};

}  // namespace rexc::detail

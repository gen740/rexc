#pragma once
#include "../base/util.hh"
#include "../scan/scan.hh"

namespace rexc::detail {

// Matching overlapping windows proves periodicity, including across the
// boundary of each block. Return only complete cycles, leaving the tail
// and the first unequal byte for normal interpretation.
inline size_t repeated_bytes(View s, size_t period) {
  if (!period || s.size() < period) return 0;
  size_t n = period;
  // One load stream suffices for a uniform run. Compare several vectors
  // before taking a branch, then locate the exact boundary below.
  if (period == 1 && s.size() >= 129) {
#if defined(REXC_DETAIL_AVX2)
    auto byte = _mm256_set1_epi8(s.front());
    for (; s.size() - n >= 128; n += 128) {
      auto p = reinterpret_cast<const __m256i*>(s.data() + n);
      auto diff = [&](int i) {
        return _mm256_xor_si256(byte, _mm256_loadu_si256(p + i));
      };
      auto v = (diff(0) | diff(1)) | (diff(2) | diff(3));
      if (!_mm256_testz_si256(v, v)) break;
    }
#elif defined(REXC_DETAIL_NEON)
    auto byte = vdupq_n_u8(s.front());
    for (; s.size() - n >= 128; n += 128) {
      auto p = reinterpret_cast<const uint8_t*>(s.data() + n);
      auto diff = [&](int i) { return veorq_u8(byte, vld1q_u8(p + 16 * i)); };
      auto lo = (diff(0) | diff(1)) | (diff(2) | diff(3));
      auto hi = (diff(4) | diff(5)) | (diff(6) | diff(7));
      if (vmaxvq_u8(lo | hi)) break;
    }
#endif
  }
  while (s.size() - n >= 32 &&
         !__builtin_memcmp(s.data() + n - period, s.data() + n, 32))
    n += 32;
  while (n < s.size() && s[n] == s[n - period]) ++n;
  return n - n % period;
}

// Ordered subsets for unanchored, capture-free searches. Each transition
// records which old start offset survives at each new instruction. This
// preserves greedy and leftmost-first semantics when several starts merge.
// The cache is private to one search, including for shared dynamic patterns.
struct LazySearch {
  using Byte = uint8_t;
  static constexpr int slots = 32, states = 48, edges = 256;

  struct State {
    Byte pc[slots];
    Byte count;
    bool locked;
  };

  struct Edge {
    Byte origin[slots];
    Byte dest;
    uint16_t row;
  };

  State state[states];
  Edge edge[edges];
  uint16_t lookup[states * 64];
  int used = 0, transitions = 0;
  Byte index[128]{};

  // An accept blocks lower priority paths, including later starts. Keep
  // higher priority paths alive until they fail or replace the match.
  static bool close(const auto& p, State& dst, Edge& e, Bits& seen, int pc,
                    Byte origin) {
    if (seen.has(pc)) return true;
    seen.set(pc);
    auto n = p.code[pc];
    if (n.op == Op::alt) {
      if (!close(p, dst, e, seen, n.a, origin)) return false;
      return (dst.count && !dst.pc[dst.count - 1]) ||
             close(p, dst, e, seen, n.b, origin);
    }
    if ((n.op != Op::byte && n.op != Op::accept) || dst.count >= slots)
      return false;
    dst.pc[dst.count] = Byte(pc);
    e.origin[dst.count++] = origin;
    if (!pc) dst.locked = true;
    return true;
  }

  int intern(const State& s, int width) {
    // The ordered PC list determines transition behavior. Hash the first
    // few instructions, then compare the complete frontier on collision.
    uint64_t key;
    // close() fills a zero-initialized State, including the unused tail.
    __builtin_memcpy(&key, s.pc, sizeof(key));
    unsigned slot = ((key ^ s.count) * 0x9e3779b97f4a7c15ULL) >> 57;
    while (index[slot]) {
      int i = index[slot] - 1;
      const auto& t = state[i];
      if (t.count == s.count && t.locked == s.locked &&
          base::equal(s.pc, s.pc + s.count, t.pc))
        return i;
      slot = (slot + 1) & 127;
    }
    if (used >= states || width < 1 || width > 64) return -1;
    index[slot] = Byte(used + 1);
    state[used] = s;
    base::fill_n(lookup + used * width, width, 0);
    return used++;
  }

  bool advance(const auto& p, int id, Byte c, Edge& e) {
    const auto& src = state[id];
    State dst{};
    dst.locked = src.locked;
    Bits seen;
    for (int i = 0; i < src.count && src.pc[i]; ++i) {
      auto n = p.code[src.pc[i]];
      if (!p.sets[n.a].has(c)) continue;
      if (!close(p, dst, e, seen, n.b, Byte(i))) return false;
      if (dst.count && !dst.pc[dst.count - 1]) break;
    }
    if (!dst.locked && !close(p, dst, e, seen, p.entry, slots)) return false;
    int next = intern(dst, p.width);
    if (next < 0) return false;
    e.dest = Byte(next);
    e.row = uint16_t(next * p.width);
    return true;
  }

  // Prove that every branch starts with at most four bytes in the
  // initial range followed by the same delimiter outside that range.
  // Bound plan construction even for nested alternatives and cycles.
  struct Delimiter {
    int byte = -1;
    unsigned width = 0;
    int budget = 64;

    bool inspect(const auto& p, int pc, Interval range, unsigned depth) {
      if (--budget < 0) return false;
      auto n = p.code[pc];
      if (n.op == Op::alt)
        return inspect(p, n.a, range, depth) && inspect(p, n.b, range, depth);
      if (n.op != Op::byte) return false;
      Interval r(p.sets[n.a]);
      if (r.hi < 0) return false;
      if (r.lo >= range.lo && r.hi <= range.hi)
        return depth < 4 && inspect(p, n.b, range, depth + 1);
      if (!depth || r.lo != r.hi || (byte >= 0 && r.lo != byte)) return false;
      byte = r.lo;
      width = base::max(width, depth);
      return true;
    }

    size_t next(View s, size_t start, Interval r) const {
      for (size_t i = start + 1; i < s.size(); ++i) {
        i = s.find(char(byte), i);
        if (i == View::npos) break;
        size_t first = i;
        while (first > start && i - first < width &&
               unsigned(static_cast<unsigned char>(s[first - 1]) - r.lo) <=
                   unsigned(r.hi - r.lo))
          --first;
        if (first < i) return first;
      }
      return View::npos;
    }
  };

  // Follow a short cycle of already observed transitions. An unlocked
  // cycle cannot pass an accept (locking is irreversible). Compose its
  // start-offset map backwards, distinguishing fresh starts at each step.
  [[gnu::noinline]] size_t accelerate(const auto& p, int id, View tail,
                                      size_t pos, size_t* offsets,
                                      auto& hot) const {
    const Edge* path[4];
    Byte classes[4];
    int next = id, row = id * p.width;
    unsigned length = 0;
    do {
      if (length >= base::size(path) || tail.size() < 4 * (length + 1)) return 0;
      auto cls = p.classes[Byte(tail[length])];
      if (cls >= p.width) return 0;
      auto ix = lookup[row + cls];
      if (!ix) return 0;
      path[length] = &edge[ix - 1];
      classes[length++] = cls;
      row = edge[ix - 1].row;
      next = edge[ix - 1].dest;
    } while (next != id);
    // Avoid compiling a cycle unlikely to repeat on this input.
    for (unsigned i = length; i < 4 * length; ++i)
      if (p.classes[Byte(tail[i])] != classes[i % length]) return 0;
    Byte origin[slots];
    auto count = state[id].count;
    for (int j = 0; j < count; ++j) {
      int src = j;
      for (unsigned k = length; k; --k) {
        src = path[k - 1]->origin[src];
        if (src == slots) {
          src += length - k;
          break;
        }
      }
      origin[j] = Byte(src);
    }
    // Applying the same map any number of times leaves the inherited
    // offsets unchanged. Fresh offsets are relative to the last cycle.
    for (int j = 0; j < count; ++j)
      if (origin[j] < slots && origin[origin[j]] != origin[j]) return 0;
    auto consumed = hot.skip(p, classes, length, tail);
    if (consumed)
      for (int j = 0; j < count; ++j) {
        auto src = origin[j];
        offsets[j] = src < slots ? offsets[src] : pos + consumed - (src - slots);
      }
    return consumed;
  }

  // Static programs share the cycle proof and offset map with the JIT.
  // Repeating the exact bytes is sufficient to repeat their class sequence.
  struct ByteCycles {
    size_t skip(const auto&, const Byte*, unsigned length, View tail) const {
      return repeated_bytes(tail, length);
    }
  };

  // Snapshot the ordered frontier before the failing transition. The
  // Thompson runner can consume the same byte without replaying the prefix.
  struct Resume {
    size_t pos = View::npos;
    size_t begin, end;
    int count;
    Byte pc[slots];
    size_t offsets[slots];
  };

  template <class Hot = decltype(nullptr)>
  [[gnu::noinline]] static bool search(const auto& p, View s, size_t start,
                                       auto* out, Hot* hot = nullptr,
                                       Resume* resume = nullptr) {
    LazySearch cache;
    State initial{};
    Edge seed;
    Bits seen;
    if (p.code.size() > limit || p.width < 1 || p.width > 64 ||
        p.names.size() != 1 || start > s.size() ||
        !close(p, initial, seed, seen, p.entry, slots))
      return false;
    Bits initials;
    if (!initial.locked) {
      for (int j = 0; j < initial.count; ++j) {
        auto& set = p.sets[p.code[initial.pc[j]].a];
        for (int k = 0; k < 4; ++k) initials.words[k] |= set.words[k];
      }
    }
    Starts starts(initials);
    Interval range(initials);
    bool skip = starts.a >= 0 || (range.hi >= 0 && range.hi - range.lo < 32);
    Delimiter delimiter;
    if (!skip || starts.a >= 0 || !delimiter.inspect(p, p.entry, range, 0))
      delimiter.byte = -1;
    int id = cache.intern(initial, p.width);
    if (id < 0) return false;
    unsigned row = id * p.width;
    size_t offsets[2][slots + 1];
    base::fill_n(offsets[0], initial.count, start);
    size_t bank = 0, begin = View::npos, end = 0;
    [[maybe_unused]] Byte visits[states]{};
    for (size_t pos = start;; ++pos) {
      const auto& current = cache.state[id];
      if (current.count && !current.pc[current.count - 1]) {
        begin = offsets[bank][current.count - 1];
        end = pos;
        if (current.count == 1) break;
      }
      if (pos == s.size() || !current.count) break;
      // Every active instruction is a member of the initial closure.
      // Only a skipped byte proves that all earlier starts are dead.
      if (!id && skip) {
        auto next = delimiter.byte >= 0 ? delimiter.next(s, pos, range)
                    : starts.a >= 0     ? starts.next(s, pos)
                                        : next_in(s, pos, range);
        if (next == View::npos) break;
        if (next != pos) {
          pos = next;
          base::fill_n(offsets[bank], initial.count, pos);
        }
      }
      auto c = static_cast<Byte>(s[pos]);
      if (p.classes[c] >= p.width) return false;
      auto ix = cache.lookup + row + p.classes[c];
      if (!*ix) {
        // Keep state zero reserved for the initial closure. Intern the
        // ordered frontier again without touching its offset bank, any
        // pending acceptance, or the position of the next input byte.
        if (cache.used == states || cache.transitions == edges) {
          auto saved = current;
          cache.used = cache.transitions = 0;
          base::fill_n(cache.index, 128, 0);
          cache.intern(initial, p.width);
          id = cache.intern(saved, p.width);
          if constexpr (!base::is_same_v<Hot, decltype(nullptr)>)
            base::fill_n(visits, states, 0);
          ix = cache.lookup + id * p.width + p.classes[c];
        }
        if (!cache.advance(p, id, c, cache.edge[cache.transitions])) {
          const auto& frontier = cache.state[id];
          if (resume) {
            resume->pos = pos;
            resume->begin = begin;
            resume->end = end;
            // A terminal accept has already been recorded above.
            auto n = frontier.count - (frontier.pc[frontier.count - 1] == 0);
            resume->count = n;
            base::copy_n(frontier.pc, n, resume->pc);
            base::copy_n(offsets[bank], n, resume->offsets);
          }
          return false;
        }
        *ix = static_cast<uint16_t>(++cache.transitions);
      }
      const auto& e = cache.edge[*ix - 1];
      row = e.row;
      id = e.dest;
      offsets[bank][slots] = pos + 1;
      for (int j = 0; j < cache.state[id].count; ++j)
        offsets[1 - bank][j] = offsets[bank][e.origin[j]];
      bank = 1 - bank;
      if constexpr (!base::is_same_v<Hot, decltype(nullptr)>) {
        if (hot && !cache.state[id].locked && (++visits[id] & 7) == 0 &&
            s.size() - pos > 64)
          pos += cache.accelerate(p, id, s.substr(pos + 1), pos + 1,
                                  offsets[bank], *hot);
      }
    }
    if (begin != View::npos) out[0] = s.substr(begin, end - begin);
    return true;
  }
};

}  // namespace rexc::detail

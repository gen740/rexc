#pragma once
#include <string>

#include "delimited.hh"
#include "jit.hh"
#include "run.hh"
#include "suffix.hh"
#include "window.hh"

namespace rexc::detail {

struct Shape {
  size_t names, sets, code, rows, edges;
};

template <auto P>
consteval Shape shape() {
  auto p = Compiler{P.view()}.build();
  return {p.names.size(), p.sets.size(), p.code.size(), p.rows.size(),
          p.edges.size()};
}

template <Shape S>
struct Frozen {
  std::array<Name, S.names> names;
  std::array<Bits, S.sets> sets;
  std::array<Node, S.code> code;
  std::array<Row, S.rows> rows;
  std::array<std::uint16_t, S.edges> edges;
  std::array<unsigned char, 256> classes;
  int entry, width;
  bool straight;
  size_t length;
  int run_set;
  size_t minimum;

  consteval Frozen(Program p)
      : classes(p.classes),
        entry(p.entry),
        width(p.width),
        straight(p.straight),
        length(p.length),
        run_set(p.run_set),
        minimum(p.minimum) {
    std::copy(p.names.begin(), p.names.end(), names.begin());
    std::copy(p.sets.begin(), p.sets.end(), sets.begin());
    std::copy(p.code.begin(), p.code.end(), code.begin());
    std::copy(p.rows.begin(), p.rows.end(), rows.begin());
    std::copy(p.edges.begin(), p.edges.end(), edges.begin());
  }
};

template <auto P>
inline constexpr Frozen<shape<P>()> program{Compiler{P.view()}.build()};

// Specialize small fixed-width patterns into independent byte tests.
// Positions of captures (including the last iteration of a repeated
// group) can be resolved at compile time.
template <auto P>
struct Fixed {
  static constexpr auto& p = program<P>;
  static constexpr auto sets = [] {
    std::array<int, p.length> result{};
    size_t pos = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte) result[pos++] = n.a;
    }
    return result;
  }();
  std::array<size_t, 2 * p.names.size()> offsets{};
  bool begin = false, end = false, possible = true;

  consteval Fixed() {
    offsets.fill(View::npos);
    size_t pos = 0;
    for (int pc = p.entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (n.op == Op::byte) ++pos;
      if (n.op == Op::save) offsets[n.a] = pos;
      if (n.op == Op::begin) {
        begin = true;
        possible &= pos == 0;
      }
      if (n.op == Op::end) {
        end = true;
        possible &= pos == p.length;
      }
    }
  }

  template <size_t I>
  constexpr bool check(unsigned char c) const {
    constexpr int id = sets[I];
    constexpr Interval range(p.sets[id]);
    if constexpr (range.hi >= 0)
      return unsigned(c - range.lo) <= unsigned(range.hi - range.lo);
    else
      return p.sets[id].has(c);
  }

  template <size_t... I>
  constexpr bool accepts(View s, size_t start, std::index_sequence<I...>) const {
    return (check<I>(static_cast<unsigned char>(s[start + I])) && ...);
  }

  // Full matches never need a candidate filter. Keep this path small
  // enough to inline into callers even when the search plan grows.
  constexpr bool full(View s) const {
    return possible && s.size() == p.length &&
           accepts(s, 0, std::make_index_sequence<p.length>{});
  }

  constexpr size_t locate(View s, Mode mode, size_t start) const {
    if (!possible || s.size() < p.length ||
        (mode == Mode::full && s.size() != p.length))
      return View::npos;
    auto last = mode == Mode::search && !begin ? s.size() - p.length : 0;
    if (end) start = std::max(start, s.size() - p.length);
    constexpr auto filter = fixed_filter(p);
    for (; start <= last; ++start) {
      if (mode == Mode::search && !begin && !end) {
#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(REXC_DISABLE_SIMD)
        // Fixed constraints bypass dynamic filter dispatch.
        if constexpr (filter.gap >= 3 && !filter.fold) {
          if (!std::is_constant_evaluated()) {
            auto hit =
                scan_pair<false>(s, start + filter.offset, last + filter.offset,
                                 filter.byte, filter.second, filter.gap);
            if (hit == View::npos) return hit;
            start = hit - filter.offset;
          } else
            start = filter.next(s, start, last);
        } else
#endif
          start = filter.next(s, start, last);
        if (start == View::npos) return start;
      }
      if (accepts(s, start, std::make_index_sequence<p.length>{})) return start;
    }
    return View::npos;
  }

  [[gnu::always_inline]] constexpr void capture(View s, size_t pos,
                                                Capture* out) const {
    if (pos == View::npos) return;
    out[0] = s.substr(pos, p.length);
    for (size_t i = 2; i < offsets.size(); i += 2)
      if (offsets[i] != View::npos)
        out[i / 2] = s.substr(pos + offsets[i], offsets[i + 1] - offsets[i]);
  }
};

template <auto P>
inline constexpr Fixed<P> fixed{};

// The static run matcher can index the entire byte alphabet directly.
// This avoids a variable word selection and shift on every input byte.
template <auto P>
struct RunTable {
  bool member[256]{};
  unsigned char masks[16]{};
  bool ascii = true;

  consteval RunTable() {
    constexpr auto& p = program<P>;
    for (int c = 0; c < 256; ++c) {
      member[c] = p.sets[p.run_set].has(c);
      if (!member[c]) continue;
      if (c >= 128)
        ascii = false;
      else
        masks[c & 15] |= 1u << (c >> 4);
    }
  }

  constexpr bool has(unsigned char c) const { return member[c]; }
};

#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
// One two-register table is enough for classes contained in a
// 32-byte band. Out-of-band NEON table indices produce zero.
struct NarrowClass {
  int lo = 256;
  std::uint8_t values[32]{};

  consteval explicit NarrowClass(const Bits& set) {
    for (int c = 0; c < 256; ++c)
      if (set.has(c)) {
        if (lo == 256) lo = c;
        if (c - lo >= 32) {
          lo = 256;
          return;
        }
        values[c - lo] = 255;
      }
  }

  size_t locate(View s, size_t i) const {
    if (i >= s.size()) return View::npos;
    auto table = vld1q_u8_x2(values);
    auto test = [&](size_t pos) {
      auto v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + pos));
      return vqtbl2q_u8(table, vsubq_u8(v, vdupq_n_u8(lo)));
    };
    for (; s.size() - i >= 64; i += 64) {
      auto a = vorrq_u8(test(i), test(i + 16));
      auto b = vorrq_u8(test(i + 32), test(i + 48));
      if (vmaxvq_u8(vorrq_u8(a, b))) break;
    }
    for (; s.size() - i >= 16; i += 16) {
      auto bits = vget_lane_u64(
          vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(test(i)), 4)), 0);
      if (bits) return i + std::countr_zero(bits) / 4;
    }
    for (; i < s.size(); ++i) {
      auto index = unsigned(static_cast<unsigned char>(s[i]) - lo);
      if (index < 32 && values[index]) return i;
    }
    return View::npos;
  }
};
#endif

template <auto P>
inline constexpr RunTable<P> run_table{};

template <auto P>
inline constexpr auto suffix_table = [] {
  constexpr Suffix suffix(program<P>);
  std::array<unsigned char, 256> result{};
  for (int i = 0; i < 256; ++i) result[i] = program<P>.sets[suffix.body].has(i);
  return result;
}();

struct Compiled {
  std::string group_names;
  Program program;
  Native native;
  Direct direct;
  Filter filter;
  // Zero disables this guard. Only anchored plans with proven width
  // can reject a subject before the search machinery runs.
  size_t anchored_width = 0;
  int initial = -1;

  bool rejects(View text, size_t start) const {
    return anchored_width && (start || text.size() < anchored_width ||
                              (initial >= 0 && text.front() != char(initial)));
  }
  // Non-empty capture-free plans can advance an iterator by replacing
  // only its whole-match span.
  enum class Simple {
    none,
    literal,
    pair,
    triple,
    ending,
    context,
    byte_class,
    run,
    choices,
    frequent_triple,
    fixed_tail,
    fields
  };
  Simple simple = Simple::none;
  char literal[64]{};
  unsigned char classes[256]{};

#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
  // X+ Y+ literal optionally followed by Y+ X+. Each boundary is
  // determined by disjoint classes. A rejected suffix cannot hide a
  // later match, so resume at the next literal, including overlaps.
  size_t word_size = 0;
  bool trailing = false;

  void build_context() {
    auto c = sequence.candidate;
    if (!sequence.valid || program.names.size() != 1 || c.second < 0 ||
        c.byte < 0)
      return;
    int second = Candidate::plus(program, program.entry);
    int pc = Candidate::plus(program, second);
    size_t n = 0;
    while (pc && Candidate::plus(program, pc) < 0) {
      auto inst = program.code[pc];
      if (inst.op != Op::byte || n == sizeof(literal)) return;
      Interval r(program.sets[inst.a]);
      if (r.lo != r.hi) return;
      literal[n++] = char(r.lo);
      pc = inst.b;
    }
    if (n < 2) return;
    if (pc) {
      if (program.code[pc].a != c.second) return;
      pc = Candidate::plus(program, pc);
      if (!pc || program.code[pc].a != c.first ||
          Candidate::plus(program, pc) != 0)
        return;
      trailing = true;
    }
    for (int i = 0; i < 256; ++i)
      classes[i] =
          program.sets[c.first].has(i) | (program.sets[c.second].has(i) << 1);
    word_size = n;
    simple = Simple::context;
  }

  Capture paired(View s, size_t start, LiteralCursor& cursor) const {
    if (start >= s.size()) return {};
    View word(literal, word_size);
    if (simple == Simple::pair) {
      auto pos = cursor.pair(s, start, word, filter.gap);
      if (pos == View::npos) return {};
      return s.substr(pos, word_size);
    }
    auto type = [&](size_t i) {
      return classes[static_cast<unsigned char>(s[i])];
    };
    size_t scan = start;
    while (s.size() - scan >= word_size + 2) {
      auto pos = cursor.pair(s, scan + 2, word, word_size - 1);
      if (pos == View::npos) break;
      scan = pos - 1;
      size_t first = pos, end = pos + word_size;
      if (type(first - 1) != 2) continue;
      do {
        --first;
      } while (first > start && type(first - 1) == 2);
      if (first == start || type(first - 1) != 1) continue;
      do {
        --first;
      } while (first > start && type(first - 1) == 1);
      if (trailing) {
        if (end == s.size() || type(end) != 2) continue;
        do {
          ++end;
        } while (end < s.size() && type(end) == 2);
        if (end == s.size() || type(end) != 1) continue;
        do {
          ++end;
        } while (end < s.size() && type(end) == 1);
      }
      return s.substr(first, end - first);
    }
    return {};
  }
#endif

  Capture scan_simple(View s, size_t start) const {
    if (start >= s.size()) return {};
#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
    if (simple == Simple::context || simple == Simple::pair) {
      LiteralCursor cursor;
      return paired(s, start, cursor);
    }
#endif
    if (simple == Simple::ending) {
      LiteralCursor cursor;
      return suffix.ending(s, start, cursor, classes);
    }
    if (simple == Simple::choices) {
      auto hit = alternatives.search(s, start);
      if (hit.empty()) return {};
      return hit;
    }
    if (simple == Simple::run) {
      Capture result;
      scan_run(program, s, Mode::search, start, &result);
      return result;
    }
    if (simple == Simple::byte_class) {
      auto pos = run.locate(program, s, start);
      if (pos != View::npos) return s.substr(pos, 1);
      return {};
    }
    if (simple == Simple::fixed_tail) {
      // A trailing singleton fixes the start one byte earlier.
      for (size_t i = start + 1; i < s.size(); ++i) {
        i = s.find(char(filter.byte), i);
        if (i == View::npos) break;
        if (classes[static_cast<unsigned char>(s[i - 1])])
          return s.substr(i - 1, 2);
      }
      return {};
    }
    if (simple == Simple::fields) {
      auto hit = delimited.search(program, s, start);
      if (hit.empty()) return {};
      return hit;
    }
    auto n = direct.length;
#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
    if (s.size() - start <= 64 && s.size() - start >= 32 && n <= 32) {
      auto p = s.data() + start;
      auto len = s.size() - start;
      auto scan = [&](size_t i) {
        return unsigned(_mm256_movemask_epi8(_mm256_cmpeq_epi8(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)),
            _mm256_set1_epi8(literal[0]))));
      };
      if (n == 1) {
        if (auto lo = scan(0)) return s.substr(start + std::countr_zero(lo), 1);
        if (auto hi = scan(len - 32))
          return s.substr(s.size() - 32 + std::countr_zero(hi), 1);
        return {};
      }
      // The final vector ends exactly at the boundary. OR removes
      // duplicate candidate positions in the overlapping lanes.
      auto bits =
          std::uint64_t(scan(0)) | (std::uint64_t(scan(len - 32)) << (len - 32));
      while (bits) {
        size_t i = std::countr_zero(bits);

        if (i > len - n) break;
        if (n >= 16) {
          auto same = [&](size_t j) {
            return _mm_movemask_epi8(_mm_cmpeq_epi8(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + j)),
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(literal + j))));
          };
          if ((same(0) & same(n - 16)) == 65535) return s.substr(start + i, n);
        } else if (s.substr(start + i, n) == View(literal, n))
          return s.substr(start + i, n);
        bits &= bits - 1;
      }
      return {};
    }
#endif
    if (n == 1) {
#if defined(__SSE2__) && !defined(REXC_DISABLE_SIMD)
      auto len = s.size() - start;
      if (len < 16) {
        for (size_t i = start; i < s.size(); ++i)
          if (s[i] == literal[0]) return s.substr(i, 1);
        return {};
      }
      if (len < 32) {
        auto scan = [&](size_t i) {
          return unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(
              _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + i)),
              _mm_set1_epi8(literal[0]))));
        };
        auto hits = scan(start) | (scan(s.size() - 16) << (len - 16));
        if (hits) return s.substr(start + std::countr_zero(hits), 1);
        return {};
      }
#endif
      auto pos = s.find(literal[0], start);
      if (pos != View::npos) return s.substr(pos, 1);
      return {};
    }
    if (n > s.size() - start) return {};
    auto last = s.size() - n;
    View needle(literal, n);
#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
    if (n >= 16 && last - start <= 48) {
      auto p = s.data();
      // Filter by the final byte, then verify each bounded candidate.
      auto c = vdupq_n_u8(literal[n - 1]);
      while (start <= last && last - start >= 15) {
        auto v =
            vld1q_u8(reinterpret_cast<const std::uint8_t*>(p + start + n - 1));
        auto eq = vceqq_u8(v, c);
        auto bits =
            vget_lane_u64(
                vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)),
                0) &
            0x1111111111111111ULL;
        while (bits) {
          size_t i = start + std::countr_zero(bits) / 4;
          if (s.substr(i, n) == needle) return s.substr(i, n);
          bits &= bits - 1;
        }
        start += 16;
      }
      for (; start <= last; ++start)
        if (p[start + n - 1] == literal[n - 1] && s.substr(start, n) == needle)
          return s.substr(start, n);
      return {};
    }
    if (n >= 16 && last - start >= 128) {
      // Probe the final byte once. A dense false hit switches back to
      // the paired filter instead of repeatedly searching the same span.
      auto hit = sparse_byte(s, start + n - 1, literal[n - 1]);
      if (hit == View::npos) return {};
      start = hit - (n - 1);
      if (s.substr(start, n) == needle) return s.substr(start, n);
      ++start;
    }
    // For common three-letter words use both alignments of the first
    // halfword. The outer pair alone admits too many false positives.
    if (simple == Simple::frequent_triple && last - start >= 64) {
      // Check adjacent pairs at even and odd starts. Only load the
      // third stream when one of the two-byte predicates survives.
      auto pair =
          vdupq_n_u16(unsigned(literal[0]) | (unsigned(literal[1]) << 8));
      auto test = [&](const std::uint8_t* ptr) {
        return vceqq_u16(vreinterpretq_u16_u8(vld1q_u8(ptr)), pair);
      };
      for (; last - start >= 63; start += 64) {
        auto p = reinterpret_cast<const std::uint8_t*>(s.data() + start);
        auto mask = [&](size_t i) {
          return vorrq_u16(test(p + i), test(p + i + 1));
        };
        auto lo = vorrq_u16(mask(0), mask(16)),
             hi = vorrq_u16(mask(32), mask(48));
        if (vmaxvq_u16(vorrq_u16(lo, hi))) {
          for (size_t i = start; i < start + 64; ++i)
            if (s[i] == literal[0] && s[i + 1] == literal[1] &&
                s[i + 2] == literal[2])
              return s.substr(i, 3);
        }
        if (last - start == 63) return {};
      }
    }
#endif
    for (; start <= last; ++start) {
      start = filter.next(s, start, last);
      if (start == View::npos) break;
      auto candidate = s.substr(start, n);
      if (n == 3) {
        if (candidate[0] == literal[0] && candidate[1] == literal[1] &&
            candidate[2] == literal[2])
          return candidate;
      } else if (candidate == needle)
        return candidate;
    }
    return {};
  }

  Alternatives alternatives;
  ClassRun run;
  Window window;
  Delimited delimited;
  Sequence sequence;
  Suffix suffix;
  std::array<size_t, 18> offsets{};

  // Only names survive compilation. Short names fit in the string's
  // inline storage even when the source pattern is much longer.
  void save_names(View s) {
    for (size_t i = 1; i < program.names.size(); ++i) {
      auto& name = program.names.entries[i];
      auto offset = group_names.size();
      group_names.append(s.substr(name.offset, name.length));
      name.offset = offset;
    }
  }

  explicit Compiled(View s, bool native_enabled) {
    Compiler cursor{s};
    if (direct.parse(cursor, filter, offsets)) {
      program.names = cursor.p.names;
      program.length = direct.length;
      if (direct.begin && direct.length) {
        anchored_width = direct.length;
        if (!filter.offset) initial = filter.byte;
      }
      if (direct.length && !direct.begin && !direct.end && !direct.run &&
          program.names.size() == 1) {
        simple = Simple::literal;
        for (size_t i = 0; i < direct.length; ++i) {
          auto r = direct.ranges[i];
          if (r.lo != r.hi) {
            simple = Simple::none;
            break;
          }
          literal[i] = char(r.lo);
        }
        if (simple == Simple::literal) {
          filter.prefer_rare(View(literal, direct.length));
#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
          if (direct.length >= 3 && literal[0] >= 'A' && literal[0] <= 'Z' &&
              literal[1] >= 'a' && literal[1] <= 'z' && filter.gap &&
              !filter.offset) {
            word_size = direct.length;
            simple = Simple::pair;
          }
#endif
          if (direct.length == 3 && literal[0] >= 'a' && literal[0] <= 'z')
            simple = Simple::triple;
#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
          if (simple == Simple::triple && letter_rank(literal[0]) >= 20 &&
              letter_rank(literal[1]) >= 20 && letter_rank(literal[2]) >= 20)
            simple = Simple::frequent_triple;
#endif
        }
      }
      save_names(s);
      if (native_enabled) native.build(program, direct);
      return;
    }
    filter = {};
    program = Compiler{s}.build();
    save_names(s);
    alternatives = Alternatives(program);
    if (alternatives.count) simple = Simple::choices;
    run = ClassRun(program);
    if (run.head < 0 && run.tail >= 0 && program.straight &&
        program.names.size() == 1)
      simple = Simple::byte_class;
    if (program.run_set >= 0 && program.minimum) simple = Simple::run;
    if (!program.straight) {
      sequence = Sequence(program);
#if defined(__AVX2__) && !defined(REXC_DISABLE_SIMD)
      build_context();
#endif
      if (!sequence.valid) {
        suffix = Suffix(program);
        if (suffix.length == 3 && suffix.head < 0) {
          for (int i = 0; i < 256; ++i)
            classes[i] = program.sets[suffix.body].has(i);
          simple = Simple::ending;
        }
        if (!suffix.length) {
          window = Window(program);
          if (window.anchored && window.length) {
            anchored_width = window.length;
            if (!window.filter.offset) initial = window.filter.byte;
          }
          delimited = Delimited(program);
          if (delimited.length && delimited.rest >= 0) simple = Simple::fields;
        }
      }
    }
    if (program.straight) {
      filter = fixed_filter(program);
      auto first = program.code[program.entry];
      if (program.names.size() == 1 && program.length == 2 &&
          first.op == Op::byte && program.code[first.b].op == Op::byte &&
          !program.code[first.b].b && filter.byte >= 0 && filter.offset == 1) {
        for (int i = 0; i < 256; ++i) classes[i] = program.sets[first.a].has(i);
        simple = Simple::fixed_tail;
      }
      if (program.names.size() <= offsets.size() / 2) {
        offsets.fill(View::npos);
        size_t pos = 0;
        for (int pc = program.entry; pc; pc = program.code[pc].b) {
          auto n = program.code[pc];
          if (n.op == Op::byte) ++pos;
          if (n.op == Op::save) offsets[n.a] = pos;
        }
      }
    }
    if (native_enabled) native.build(program, direct);
  }
};

}  // namespace rexc::detail

#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include "../scan/scan.hh"

namespace rexc::experimental::impl {

using detail::Op;
using detail::View;

// A transient view of the combined program, used only during planning.
struct SetGraph {
  std::span<const detail::Node> code;
  std::span<const detail::Bits> sets;
  std::span<const std::uint16_t> entries;
  unsigned contexts;
};

// Equal-width literal sets on a small alphabet can index every
// possible window exactly. Zero is reserved for unknown symbols
// and for the missing prefix of the first incomplete windows.
struct PackedLiterals {
  unsigned bits = 0, length = 0;
  int alphabet = -1;
  std::uint8_t rank[256]{}, stamp = 0;
  std::vector<std::uint8_t> seen;
  std::vector<std::uint16_t> tokens;

  bool build(const SetGraph& re) {
    if (re.entries.size() < 8) return false;
    unsigned symbols = 0;
    int lo = 255, hi = 0;
    for (auto pc : re.entries) {
      unsigned width = 0;
      while (re.code[pc].op == Op::byte) {
        auto n = re.code[pc];
        detail::Interval r(re.sets[n.a]);
        if (r.lo != r.hi || ++width > 16) return false;
        if (!rank[r.lo]) {
          if (++symbols > 255) return false;
          lo = std::min(lo, r.lo);
          hi = std::max(hi, r.hi);
          rank[r.lo] = static_cast<std::uint8_t>(symbols);
        }
        pc = std::uint16_t(n.b);
      }
      if (re.code[pc].op != Op::accept || !width || (length && length != width))
        return false;
      length = width;
    }
    if (hi - lo < 32) alphabet = std::min(lo, 224);
    bits = std::bit_width(symbols);
    if (length * bits > 16) return false;
    seen.resize(1u << (length * bits));
    tokens.reserve(re.entries.size());
    for (auto pc : re.entries) {
      unsigned value = 0;
      while (re.code[pc].op == Op::byte) {
        auto n = re.code[pc];
        value = (value << bits) | rank[detail::Interval(re.sets[n.a]).lo];
        pc = std::uint16_t(n.b);
      }
      tokens.push_back(std::uint16_t(value));
    }
    return true;
  }

  std::vector<std::size_t> matches(View text) {
    if (!++stamp) {
      std::fill(seen.begin(), seen.end(), 0);
      ++stamp;
    }
    if (text.size() < length) return {};
    auto p = reinterpret_cast<const unsigned char*>(text.data());
    auto marked = seen.data();
    if (length == 2 || length == 3) {
      // Pair adjacent windows so every symbol needs just one lookup.
      auto n = text.size() - length + 1;
      std::size_t i = 0;
#ifdef REXC_DETAIL_NEON
      if (alphabet >= 0 && text.size() >= 32) {
        // The entire alphabet fits a pair of tables. The base is at
        // most 224, so lower bytes wrap to indices >= 32 and map to
        // zero, just like unknown bytes above this window.
        auto table = vld1q_u8_x2(rank + alphabet);
        auto codes = [&](std::size_t j) {
          return vqtbl2q_u8(table,
                            vsubq_u8(vld1q_u8(p + j), vdupq_n_u8(alphabet)));
        };
        auto record = [&](uint8x8_t a, uint8x8_t b, uint8x8_t c) {
          auto keys = vmlal_u8(vmovl_u8(b), a, vdup_n_u8(1u << bits));
          if (length == 3)
            keys = vaddq_u16(vmulq_n_u16(keys, 1u << bits), vmovl_u8(c));
          alignas(16) std::uint16_t indices[8];
          vst1q_u16(indices, keys);
          for (auto key : indices) marked[key] = stamp;
        };
        auto a = codes(0);
        for (; text.size() - i >= 32; i += 16) {
          auto tail = codes(i + 16);
          auto b = vextq_u8(a, tail, 1), c = vextq_u8(a, tail, 2);
          record(vget_low_u8(a), vget_low_u8(b), vget_low_u8(c));
          record(vget_high_u8(a), vget_high_u8(b), vget_high_u8(c));
          a = tail;
        }
      }
#endif
      auto code = [&](std::size_t j) { return unsigned(rank[p[j]]); };
      auto a = code(i), b = code(i + 1);
      for (; i + 4 <= n; i += 4) {
        auto c = code(i + 2), d = code(i + 3), e = code(i + 4);
        auto ab = a << bits | b, cd = c << bits | d;
        if (length == 2) {
          marked[ab] = stamp;
          marked[b << bits | c] = stamp;
          marked[cd] = stamp;
          marked[d << bits | e] = stamp;
          a = e;
          if (i + 4 < n) b = code(i + 5);
        } else {
          auto f = code(i + 5);
          marked[ab << bits | c] = stamp;
          marked[b << (2 * bits) | cd] = stamp;
          marked[cd << bits | e] = stamp;
          marked[d << (2 * bits) | e << bits | f] = stamp;
          a = e;
          b = f;
        }
      }
      for (; i < n; ++i) {
        auto key = code(i) << bits | code(i + 1);
        if (length == 3) key = key << bits | code(i + 2);
        marked[key] = stamp;
      }
    } else {
      unsigned mask = unsigned(seen.size() - 1), key = 0;
      for (unsigned char c : text) {
        key = key << bits | rank[c];
        marked[key & mask] = stamp;
      }
    }
    std::vector<std::size_t> result;
    for (std::size_t i = 0; i < tokens.size(); ++i)
      if (seen[tokens[i]] == stamp) result.push_back(i);
    return result;
  }
};

// When the alphabet of initial bytes covers most of the subject,
// sample a four-byte word shared by a block of possible starts.
// Each table bit identifies one alignment. Hash collisions admit extra
// candidates but never replace the normal DFA verification.
struct SetFingerprints {
  std::vector<std::uint16_t> positions;
  unsigned stride = 0;

  static auto hashes(const char* p) {
    std::uint32_t word;
    std::memcpy(&word, p, sizeof(word));
    auto h = word * 2654435761u;
    return std::pair{h >> 16, 256u << ((h >> 8) & 7)};
  }

  void build(const SetGraph& re) {
    constexpr unsigned capacity = 11;
    if (re.entries.size() < 8) return;
    std::vector<std::array<char, capacity>> keys;
    keys.reserve(re.entries.size());
    unsigned shortest = capacity;
    for (auto pc : re.entries) {
      auto& key = keys.emplace_back();
      unsigned used = 0;
      while (used < shortest) {
        auto n = re.code[pc];
        pc = std::uint16_t(n.b);
        if (n.op == Op::save) continue;
        if (n.op != Op::byte) break;
        detail::Interval r(re.sets[n.a]);
        if (r.lo != r.hi) break;
        key[used++] = char(r.lo);
      }
      if (used < 5) return;
      shortest = used;
    }
    stride = shortest - 3;
    positions.resize(65536);
    for (const auto& key : keys)
      for (unsigned j = 0; j < stride; ++j) {
        auto [index, flag] = hashes(key.data() + j);
        auto bit = 1u << (stride - 1 - j);
        positions[index] |= bit | flag;
      }
  }

  std::size_t next(View text, std::size_t pos) const {
    auto query = [&](std::size_t at) {
      auto [index, flag] = hashes(text.data() + at);
      unsigned row = positions[index];
      return (row & flag) ? row & 255 : 0u;
    };
    auto probe = [&](std::size_t at) { return query(at + stride - 1); };
    auto verify = [&](unsigned bits) {
      for (; bits; bits &= bits - 1) {
        auto bit = std::countr_zero(bits);
        auto candidate = pos + (bit / 8) * stride + bit % 8;
        if (text.size() - candidate < stride + 3) break;
        // Check the opposite end of the prefix independently. A
        // common four-byte header alone need never enter the DFA.
        if (bit % 8 ? probe(candidate) & 1
                    : query(candidate) & (1u << (stride - 1)))
          return candidate;
      }
      return View::npos;
    };
    for (; text.size() - pos >= 4 * stride + 3; pos += 4 * stride) {
      auto bits = probe(pos) | (probe(pos + stride) << 8) |
                  (probe(pos + 2 * stride) << 16) |
                  (probe(pos + 3 * stride) << 24);
      if (bits)
        if (auto hit = verify(bits); hit != View::npos) return hit;
    }
    for (; text.size() - pos >= stride + 3; pos += stride)
      if (auto hit = verify(probe(pos)); hit != View::npos) return hit;
    return View::npos;
  }
};

// At an empty frontier only new starts matter. Intersect the literal
// bytes in each deterministic prefix. A common marker may occur at
// different displacements, so keep the entire possible start interval.
struct SetPrefix {
  detail::Starts keys;
  SetFingerprints fingerprints;
  std::size_t near = 0, far = 0;
  detail::Bits before, after;
  bool check_next = false, line_only = false, by_class = false, indented = false;

  // Multiline starts may have an arbitrarily long class run before
  // the first key. Recover the line start from the key. Disjoint sets
  // ensure that two candidate keys never inspect the same run.
  bool indentation(const SetGraph& re) {
    detail::Bits skip, symbols, follower;
    bool check = true;
    for (auto pc : re.entries) {
      auto anchor = re.code[pc];
      if (!anchor.a) return false;
      auto loop = re.code[anchor.b];
      if (loop.op != Op::alt && loop.op != Op::lazy) return false;
      auto body = re.code[loop.a], key = re.code[loop.b];
      if (body.op != Op::byte || body.b != anchor.b || key.op != Op::byte)
        return false;
      auto next = re.code[key.b];
      check &= next.op == Op::byte;
      for (int k = 0; k < 4; ++k) {
        skip.words[k] |= re.sets[body.a].words[k];
        symbols.words[k] |= re.sets[key.a].words[k];
        if (check) follower.words[k] |= re.sets[next.a].words[k];
      }
    }
    for (int k = 0; k < 4; ++k)
      if (skip.words[k] & symbols.words[k]) return false;
    detail::Starts starts(symbols);
    if (starts.a < 0) return false;
    before = skip;
    after = follower;
    check_next = check;
    keys = starts;
    indented = true;
    return true;
  }

  // A leading split may have no deterministic prefix. Its epsilon
  // closure still gives a safe set of initial bytes, unless some
  // branch can reach accept without consuming anything.
  void initials(const SetGraph& re, bool anchored) {
    std::vector<std::uint16_t> todo(re.entries.begin(), re.entries.end()),
        remaining;
    std::vector<unsigned char> visited(re.code.size());
    for (int depth = 1; depth <= 2; ++depth) {
      detail::Bits symbols;
      while (!todo.empty()) {
        auto pc = todo.back();
        todo.pop_back();
        if (visited[pc] == depth) continue;
        visited[pc] = depth;
        auto n = re.code[pc];
        if (n.op == Op::accept) return;
        if (n.op == Op::byte) {
          for (int k = 0; k < 4; ++k) symbols.words[k] |= re.sets[n.a].words[k];
          if (depth == 1) remaining.push_back(std::uint16_t(n.b));
          continue;
        }
        if (n.op == Op::alt || n.op == Op::lazy)
          todo.push_back(std::uint16_t(n.a));
        todo.push_back(std::uint16_t(n.b));
      }
      if (depth == 1) {
        if (anchored) {
          line_only = check_next = true;
          keys.a = '\n';
          after = symbols;
          return;
        }
        select(symbols);
        if (keys.a < 0) return;
        todo.swap(remaining);
      } else {
        after = symbols;
        check_next = true;
      }
    }
  }

  void select(detail::Bits first) {
    keys = detail::Starts(first);
    if (keys.a < 0) {
      int count = 0;
      for (auto word : first.words) count += std::popcount(word);
      if ((count && count <= 64) || fingerprints.stride) {
        by_class = true;
        after = first;
      }
    }
  }

  void build(const SetGraph& re) {
    constexpr std::size_t depth = 16;
    auto visit = [&](std::uint16_t pc, auto byte) {
      std::size_t i = 0, optional = 0;
      while (i + optional < depth) {
        auto n = re.code[pc];
        if (n.op == Op::byte) {
          if (byte(i++, optional, re.sets[n.a])) break;
        } else if (i && (n.op == Op::alt || n.op == Op::lazy)) {
          // A one-byte option can shift a later required key by one
          // position. Its taken and skipped arms must join immediately.
          auto body = re.code[n.a];
          if (body.op != Op::byte || body.b != n.b) break;
          ++optional;
        } else if (n.op != Op::save && n.op != Op::begin && n.op != Op::end &&
                   n.op != Op::boundary)
          break;
        pc = std::uint16_t(n.b);
      }
    };
    if (re.entries.empty()) return;
    detail::Bits first, common, columns[depth]{};
    std::size_t fixed = depth;
    common.invert();
    bool at_line =
        std::all_of(re.entries.begin(), re.entries.end(),
                    [&](auto pc) { return re.code[pc].op == Op::begin; });
    if (at_line && indentation(re)) return;
    for (auto pc : re.entries) {
      detail::Bits literals;
      bool nonempty = false;
      std::size_t width = 0;
      visit(pc, [&](std::size_t i, std::size_t optional, const auto& set) {
        nonempty = true;
        if (!optional) {
          ++width;
          for (int k = 0; k < 4; ++k) columns[i].words[k] |= set.words[k];
        }
        detail::Interval range(set);
        if (range.lo == range.hi) literals.set(range.lo);
        return false;
      });
      if (!nonempty) return initials(re, at_line);
      fixed = std::min(fixed, width);
      for (int k = 0; k < 4; ++k) common.words[k] &= literals.words[k];
    }
    first = columns[0];
    if (at_line) {
      line_only = check_next = true;
      keys.a = '\n';
      after = first;
      return;
    }
    keys = detail::Starts(first);
    if (keys.b >= 0 && !re.contexts && (keys.a ^ keys.b) != 32) return;
    int key = -1;
    for (int k = 0; k < 4; ++k)
      if (common.words[k]) {
        key = k * 64 + std::countr_zero(common.words[k]);
        break;
      }
    if (key < 0) {
      // Identifiers often end in a much narrower alphabet than the
      // first letter. Only unshifted columns can identify a start.
      auto count = [](const detail::Bits& set) {
        int n = 0;
        for (auto w : set.words) n += std::popcount(w);
        return n;
      };
      if (keys.a < 0) {
        auto limit = std::min(16, count(first) / 2);
        for (std::size_t i = 1; i < fixed; ++i) {
          int n = count(columns[i]);
          if (n && n <= limit) {
            by_class = true;
            after = columns[i];
            near = i;
            limit = n - 1;
          }
        }
        if (by_class) return;
        fingerprints.build(re);
      }
      return select(first);
    }
    fingerprints.build(re);
    keys.a = key;
    keys.b = -1;
    near = depth;
    check_next = true;
    for (auto pc : re.entries) {
      bool marker = false, follower = false;
      std::size_t shift = 0;
      visit(pc, [&](std::size_t i, std::size_t optional, const auto& set) {
        if (marker) {
          if (shift != optional) return true;
          for (int k = 0; k < 4; ++k) after.words[k] |= set.words[k];
          follower = true;
          return true;
        }
        detail::Interval r(set);
        if (r.lo == key && r.hi == key) {
          marker = true;
          shift = optional;
          near = std::min(near, i);
          far = std::max(far, i + optional);
        }
        return false;
      });
      check_next &= follower;
    }
  }

  bool enabled() const { return keys.a >= 0 || by_class; }

  std::size_t next(View text, std::size_t pos) const {
    if (text.size() - pos <= near) return View::npos;
    if (by_class) {
      if (fingerprints.stride && !near) return fingerprints.next(text, pos);
      pos += near;
      for (; text.size() - pos >= 32; pos += 32) {
        auto lanes = detail::ByteMask{after}.mask(text.data() + pos);
        if (lanes) return pos + std::countr_zero(lanes) - near;
      }
      for (; pos < text.size(); ++pos)
        if (after.has(static_cast<unsigned char>(text[pos]))) return pos - near;
      return View::npos;
    }
    if (line_only) {
      if (!pos && after.has(static_cast<unsigned char>(text[0]))) return 0;
      if (pos) --pos;
    }
    auto i = keys.next(text, pos + near);
    for (;;) {
      if (i == View::npos) return i;
      if (check_next) {
        auto end = text.size() - 1;
        if (i == end) return View::npos;
        if (!after.has(static_cast<unsigned char>(text[i + 1]))) {
          i = keys.next_with(text, i + 1, end, after, 1);
          if (i == View::npos) return i;
        }
      }
      if (!indented) break;
      auto start = i;
      while (start > pos && text[start - 1] != '\n' &&
             before.has(static_cast<unsigned char>(text[start - 1])))
        --start;
      if (!start || text[start - 1] == '\n') return start;
      i = keys.next(text, i + 1);
    }
    if (line_only) return i + 1;
    auto start = i - pos <= far ? pos : i - far;
    return fingerprints.stride ? fingerprints.next(text, start) : start;
  }
};

}  // namespace rexc::experimental::impl

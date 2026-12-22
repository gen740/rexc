#pragma once
#include "../engine/count_dfa.hh"
#include "../scan/fixed_mask.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// For alternatives ending in a universal scalar, prove when no higher
// priority path can consume the second character. Other positions use
// the ordinary ordered matcher, including all malformed sequences.
struct ScalarSingle {
  using Mask = std::uint32_t;

  static bool supports(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    if (a.mixed || !p.min_bytes || a.sets.size() > 32 || p.code.size() > 64 ||
        p.code[p.entry].op != Op::alt)
      return false;
    auto tail = p.code[p.code[p.entry].b];
    if (tail.op != Op::byte || tail.b) return false;
    auto& v = a.sets[tail.a].spans;
    if (v.size() != 1 || v[0].lo != 0 || v[0].hi != 0x10ffff) return false;
    for (auto n : p.code)
      if (n.op != Op::alt && n.op != Op::byte && n.op != Op::accept &&
          n.op != Op::save)
        return false;
    return true;
  }

  struct Class {
    Mask bits, longer;
  };

  detail::CountDfa counter;
  std::once_flag once;
  std::vector<Class> classes;
  std::vector<unsigned char> ids;
  int exception = -1;

  auto accepts() const {
    return [this](int id, int c) { return classes[c].bits & (Mask{1} << id); };
  }

  void build(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    std::vector<std::pair<int, Mask>> events;
    for (size_t i = 0; i < a.sets.size(); ++i)
      for (auto v : a.sets[i].spans) {
        events.emplace_back(v.lo, Mask(1) << i);
        events.emplace_back(v.hi + 1, Mask(1) << i);
      }
    std::sort(events.begin(), events.end());
    Mask bits = 0;
    int last = 0;
    for (auto [at, delta] : events) {
      if (last < at) {
        size_t id = 0;
        while (id < classes.size() && classes[id].bits != bits) ++id;
        if (id == 256) {
          ids.clear();
          return;
        }
        if (id == classes.size()) classes.push_back({bits, 0});
        ids.resize(at, static_cast<unsigned char>(id));
        last = at;
      }
      bits ^= delta;
    }
    for (auto& c : classes) {
      std::uint64_t seen[2]{};
      auto visit = [&](auto&& self, int pc, int depth) -> bool {
        auto bit = std::uint64_t(1) << pc;
        if (seen[depth] & bit) return false;
        seen[depth] |= bit;
        auto n = p.code[pc];
        if (n.op == Op::accept) return true;
        if (n.op == Op::save) return self(self, n.b, depth);
        if (n.op == Op::alt)
          return self(self, n.a, depth) || self(self, n.b, depth);
        Mask tag = Mask(1) << n.a;
        if (depth)
          c.longer |= tag;
        else if (c.bits & tag)
          return self(self, n.b, 1);
        return false;
      };
      visit(visit, p.entry, 0);
    }
    Mask ascii = 0;
    for (int i = 0; i < 128; ++i) ascii |= classes[ids[i]].bits;
    for (int i = 0; i < 128; ++i)
      if (classes[ids[i]].longer & ascii) {
        if (exception >= 0) {
          exception = 128;
          break;
        }
        exception = i;
      }
  }

  // For an ASCII head with no longer ASCII continuation, the next
  // ASCII byte proves the match is one scalar long. Leave one byte
  // unconsumed at the edge of a run for the full lookahead below.
  template <bool Count>
  size_t ascii_prefix(View s) const {
    size_t limit = Count ? s.size() : std::min<size_t>(s.size(), 128);
    size_t n = 0;
#ifdef REXC_DETAIL_AVX2
    const auto tag = _mm256_set1_epi8(char(exception));
    auto mask = [&](size_t i) {
      auto bytes =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s.data() + i));
      return _mm256_or_si256(bytes, _mm256_cmpeq_epi8(bytes, tag));
    };
    for (; limit - n >= 128; n += 128) {
      auto a = _mm256_or_si256(mask(n), mask(n + 32));
      auto b = _mm256_or_si256(mask(n + 64), mask(n + 96));
      if (_mm256_movemask_epi8(_mm256_or_si256(a, b))) break;
    }
    for (; limit - n >= 32; n += 32) {
      unsigned bits = _mm256_movemask_epi8(mask(n));
      if (bits) return n + std::countr_zero(bits);
    }
#elif defined(REXC_DETAIL_NEON)
    const auto tag = vdupq_n_u8(exception);
    auto mask = [&](size_t i) {
      auto bytes = vld1q_u8(reinterpret_cast<const std::uint8_t*>(s.data() + i));
      return vorrq_u8(bytes, vceqq_u8(bytes, tag));
    };
    for (; limit - n >= 64; n += 64) {
      auto a = vorrq_u8(mask(n), mask(n + 16));
      auto b = vorrq_u8(mask(n + 32), mask(n + 48));
      if (vmaxvq_u8(vorrq_u8(a, b)) >= 128) break;
    }
    for (; limit - n >= 16; n += 16) {
      auto bad = vcgeq_u8(mask(n), vdupq_n_u8(128));
      if (vmaxvq_u8(bad)) return n + detail::first_true_lane(bad);
    }
#else
    for (; limit - n >= 32; n += 32)
      if (!detail::FixedMask::ascii_block(s.data() + n) ||
          (exception >= 0 && std::memchr(s.data() + n, exception, 32)))
        break;
#endif
    return n;
  }

  template <bool Count = false>
  size_t next(View s, size_t pos, size_t& remaining) const {
    if (exception < 128 && s.size() - pos >= 32 &&
        static_cast<unsigned char>(s[pos]) < 128) {
      auto n = ascii_prefix<Count>(s.substr(pos));
      if (n >= 2) {
        remaining = n - 2;
        return pos + 1;
      }
    }
    auto end = pos;
    int c = utf8::impl::scalar(s, end);
    if (c < 0) return pos;
    auto longer = classes[ids[c]].longer;
    if (longer && end < s.size()) {
      auto at = end;
      int following = utf8::impl::scalar(s, at);
      if (following < 0 || (longer & classes[ids[following]].bits)) return pos;
    }
    return end;
  }
};

}  // namespace rexc::unicode::impl

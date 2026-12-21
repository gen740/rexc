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

#ifdef REXC_DETAIL_AVX2
  // In an all-ASCII subject with no exceptional heads, every scalar
  // consumes one byte. Any uncertainty falls back to ordered matching.
  [[gnu::noinline]] bool all_single(View s) const {
    const auto tag = _mm256_set1_epi8(char(exception));
    auto mask = [&](size_t i) {
      auto bytes =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s.data() + i));
      return _mm256_or_si256(bytes, _mm256_cmpeq_epi8(bytes, tag));
    };
    if (exception >= 128 || s.size() < 32 || _mm256_movemask_epi8(mask(0)))
      return false;
    size_t i = 32;
    while (s.size() - i >= 128) {
      auto a = _mm256_or_si256(mask(i), mask(i + 32));
      auto b = _mm256_or_si256(mask(i + 64), mask(i + 96));
      if (_mm256_movemask_epi8(_mm256_or_si256(a, b))) return false;
      i += 128;
    }
    while (s.size() - i >= 32) {
      if (_mm256_movemask_epi8(mask(i))) return false;
      i += 32;
    }
    return i == s.size() || !_mm256_movemask_epi8(mask(s.size() - 32));
  }
#endif

  size_t next(View s, size_t pos, size_t& remaining) const {
    // A multibyte lead rules out an ASCII packet before the block load.
    if (exception < 128 && s.size() - pos >= 32 &&
        static_cast<unsigned char>(s[pos]) < 128 &&
        detail::FixedMask::ascii_block(s.data() + pos) &&
        (exception < 0 || !std::memchr(s.data() + pos, exception, 31))) {
      // Keep the last byte for lookahead. On long ASCII runs amortize
      // the exception check over three more blocks, including lane 31.
      remaining = 30;
      if (s.size() - pos >= 128 &&
          detail::FixedMask::ascii_block(s.data() + pos + 32) &&
          detail::FixedMask::ascii_block(s.data() + pos + 64) &&
          detail::FixedMask::ascii_block(s.data() + pos + 96) &&
          (exception < 0 || !std::memchr(s.data() + pos + 31, exception, 96)))
        remaining = 126;
      return pos + 1;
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

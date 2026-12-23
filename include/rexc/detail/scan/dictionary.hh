#pragma once
#include "../base/storage.hh"
#include "../engine/run.hh"
#include "scan_keys.hh"

namespace rexc::detail {

// An ordered Aho-Corasick trie for long alternations of nonempty literals.
// Keep the longest terminal suffix at each state. Shorter suffixes ending
// at the same byte always start later. At equal starts, source order wins.
class Dictionary {
  struct State {
    int child = 0, sibling = 0, failure = 0, output = 0;
    int priority = 0, depth = 0;
    unsigned char byte = 0, accepted = 0;
  };

  PairKeys keys;
  // A shared folded prefix lets the filter test two separated bytes.
  // Verification still follows the exact, case-sensitive trie.
  size_t gap = 1;
  unsigned char anchor = 0;
  int single_lead = -1;
  int root[256]{};
  // All byte pairs have a fixed index. Value-initialize the table once
  // without maintaining a vector length while clearing the 64K cells.
  using PairTable = base::Array<uint16_t, 256 * 256>;
  base::Box<PairTable> pairs;

  int fast_pair(unsigned char a, unsigned char b) const {
    return (*pairs)[(unsigned(a) << 8) | b];
  }

  base::Vec<State> nodes{1};

  // Small maximum depth bounds the cost of restarting at each
  // candidate. In that case use dense rows near the root in place
  // of failure links and skip windows containing absent bytes.
  base::Vec<int> dense;
  base::Box<int[]> first_pair;
  unsigned char columns[256]{};
  size_t minimum = View::npos, maximum = 0;
  bool alphabet[256]{};
#ifdef REXC_DETAIL_NEON
  unsigned char low = 255, high = 0;

  // A run inside the alphabet's bounding interval is necessary. Skip
  // windows containing separators before consulting individual trie rows.
  uint64_t starts(const unsigned char* data) const {
    auto in = [&](int at) {
      auto d = vsubq_u8(vld1q_u8(data + at), vdupq_n_u8(low));
      return vcleq_u8(d, vdupq_n_u8(high - low));
    };
    uint64_t runs = ByteMask::pack(in(0), in(16));
    runs |= uint64_t(ByteMask::pack(in(32), in(48))) << 32;
    runs &= runs >> 1;
    runs &= runs >> 2;
    runs &= runs >> 4;
    return minimum >= 12 ? runs & (runs >> 4) : runs;
  }
#endif
#ifdef REXC_DETAIL_AVX2
  unsigned char mask[16]{};

  // Fold the two halves of each 32-byte range onto one bit.
  // This may admit extra candidates, which the trie verifies.
  unsigned starts(const unsigned char* data) const {
    auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data));
    auto table = _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(mask)));
    auto nibble = _mm256_set1_epi8(15);
    auto bits = _mm256_setr_epi8(1, 1, 2, 2, 4, 4, 8, 8, 16, 16, 32, 32, 64, 64,
                                 -128, -128, 1, 1, 2, 2, 4, 4, 8, 8, 16, 16, 32,
                                 32, 64, 64, -128, -128);
    auto lo = _mm256_shuffle_epi8(table, _mm256_and_si256(v, nibble));
    auto hi = _mm256_shuffle_epi8(
        bits, _mm256_and_si256(_mm256_srli_epi16(v, 4), nibble));
    unsigned runs = ~unsigned(_mm256_movemask_epi8(
        _mm256_cmpeq_epi8(_mm256_and_si256(lo, hi), _mm256_setzero_si256())));
    runs &= runs >> 1;
    runs &= runs >> 2;
    return runs & (runs >> 4);
  }
#endif

  int edge(int q, unsigned char c) const {
    if (!q) return root[c];
    if (!dense.empty() && nodes[q].output)
      return dense[nodes[q].output + columns[c]];
    for (int i = nodes[q].child; i; i = nodes[i].sibling)
      if (nodes[i].byte == c) return i;
    return 0;
  }

  int advance(int q, unsigned char c) const {
    while (q) {
      if (int i = edge(q, c)) return i;
      q = nodes[q].failure;
    }
    return root[c];
  }

  // In a short, uniform trie this is the node immediately before
  // the first fork. Compare its entire path with one prefix check.
  int stem = 0;
  char prefix[32]{};
  Bits endings;

  struct Prefix {
    uint32_t key = 0;
    int node = 0;
  };

  void insert(View literal, int priority, Prefix* cache, unsigned shift) {
    minimum = base::min(minimum, literal.size());
    maximum = base::max(maximum, literal.size());
    if (literal.size() < 2)
      keys.count = PairKeys::capacity + 1;
    else
      keys.add((unsigned char)literal[0], (unsigned char)literal[1]);
    int q = 0;
    // Remember recent four-byte prefixes during construction only.
    // Collisions replace the entry and never change trie priority.
    Prefix* slot = nullptr;
    if (cache && literal.size() >= 4) {
      uint32_t key;
      __builtin_memcpy(&key, literal.data(), sizeof(key));
      slot = cache + ((key * 2654435761u) >> shift);
      if (slot->key == key && slot->node) {
        q = slot->node;
        literal.remove_prefix(4);
        slot = nullptr;
      } else {
        slot->key = key;
      }
    }
    size_t i = 0;
    while (i < literal.size()) {
      int next = edge(q, static_cast<unsigned char>(literal[i]));
      if (!next) break;
      q = next;
      ++i;
      if (slot && nodes[q].depth == 4) {
        slot->node = q;
        slot = nullptr;
      }
    }
    if (i < literal.size()) {
      // After the first missing edge the whole suffix is new, with
      // consecutive indices. Only the first transition has siblings.
      int first = int(nodes.size());
      int depth = nodes[q].depth;
      int sibling = nodes[q].child;
      unsigned char inherited = nodes[q].accepted;
      if (!q) root[static_cast<unsigned char>(literal[i])] = first;
      nodes[q].child = first;
      if (slot) slot->node = first + 3 - depth;
      for (; i < literal.size(); ++i) {
        unsigned char c = literal[i];
        alphabet[c] = true;
        State t;
        t.child = i + 1 < literal.size() ? first + 1 : 0;
        t.sibling = sibling;
        t.accepted = inherited;
        t.byte = c;
        t.depth = ++depth;
        nodes.push_back(t);
        sibling = 0;
        ++first;
      }
      q = first - 1;
    }
    if (!nodes[q].priority) {
      nodes[q].priority = priority;
      if (maximum <= 32 && !nodes[q].accepted)
        inherit(q, static_cast<unsigned char>(nodes[q].depth));
    }
  }

  // Alternatives arrive in priority order. An existing best prefix
  // always wins. When a shorter word arrives later, propagate its
  // length only through nodes that have no accepting prefix yet.
  // Each node is marked once, with recursion bounded by the trie limit.
  void inherit(int q, unsigned char length) {
    nodes[q].accepted = length;
    for (int i = nodes[q].child; i; i = nodes[i].sibling)
      if (!nodes[i].accepted) inherit(i, length);
  }

  void link() {
    base::Vec<int> queue(1);
    queue.reserve(nodes.size());
    for (size_t i = 0; i < queue.size(); ++i) {
      int p = queue[i];
      for (int j = nodes[p].child; j; j = nodes[j].sibling) {
        auto& t = nodes[j];
        if (p) t.failure = advance(nodes[p].failure, t.byte);
        t.output = t.priority ? j : nodes[t.failure].output;
        queue.push_back(j);
      }
    }
  }

  void prepare_uniform(int node) {
    // Only follow exact, unbranched edges. The final byte is checked
    // separately, so even duplicate words stop before the terminal.
    while (nodes[node].depth < int(maximum)) {
      stem = node;
      prefix[nodes[node].depth - 1] = char(nodes[node].byte);
      node = nodes[node].child;
      if (nodes[node].sibling) break;
    }
    for (const auto& n : nodes)
      if (n.priority) endings.set(n.byte);
  }

  // Keep this bounded verifier out of the general trie scan loop.
  [[gnu::noinline]] Capture search_uniform(View text, size_t pos) const {
    View head(prefix, nodes[stem].depth);
    auto hit = search_fixed_words(
        text, pos, maximum, char(single_lead), endings, [&](View word) {
          if (!word.starts_with(head)) return false;
          if (head.size() + 1 == maximum) return true;
          int node = stem;
          for (unsigned char byte : word.substr(head.size())) {
            node = edge(node, byte);
            if (!node) return false;
          }
          return nodes[node].priority != 0;
        });
    return hit.empty() ? Capture{} : Capture(hit);
  }

 public:
  size_t min_width() const { return minimum; }

  // A strict syntax subset. All other input goes to the ordinary parser,
  // including malformed wrappers, escaped metacharacters and empty branches.
  static bool candidate(View pattern) {
    if (pattern.size() < 64 || pattern.size() > 8 * 1024 * 1024 ||
        pattern.find('|') == View::npos)
      return false;
    if (pattern.size() < 256 &&
        base::count(pattern.begin(), pattern.end(), '|') < 8)
      return false;
    return true;
  }

  static base::Box<Dictionary> parse(View pattern) {
    if (!candidate(pattern)) return {};
    // Validate and insert in one pass. Do not allocate a trie until
    // the first alternative has passed the literal syntax checks.
    base::Box<Dictionary> result;
    View common;
    // Track only two folded fingerprints. There is no need for
    // a second SIMD lookup table while inserting the alternatives.
    unsigned first = 0, second = 0;
    bool distinct = false;
    int rank = 0;
    base::Box<Prefix[]> cache;
    unsigned shift =
        32 - base::clamp(int(base::bit_width(pattern.size())) - 5, 8, 16);
    auto append = [&](View part) {
      if (!rank++) {
        result = base::make_box<Dictionary>();
        if (pattern.size() >= 16384)
          cache = base::make_box<Prefix[]>(1u << (32 - shift));
        result->nodes.reserve(base::min<size_t>(pattern.size() / 2, 512 * 1024));
      }
      if (rank == 1)
        common = part.substr(0, 8);
      else if (common.size() >= 4) {
        size_t n = 0;
        while (n < base::min(common.size(), part.size()) &&
               (common[n] | 32) == (part[n] | 32))
          ++n;
        common = common.substr(0, n);
      }
      if (!distinct && part.size() >= 4) {
        auto key = (unsigned(static_cast<unsigned char>(part[0])) << 8) |
                   static_cast<unsigned char>(part[3]) | 0x2020u;
        if (!first)
          first = key;
        else if (key != first) {
          if (!second)
            second = key;
          else if (key != second)
            distinct = true;
        }
      }
      result->insert(part, rank, cache.get(), shift);
      return true;
    };
    if (!for_each_literal(pattern, append)) return {};
    // Two folded heads can share a more selective interior fingerprint.
    // Keep the exact trie as the authority for both bytes and priority.
    if (result->keys.count == 2 && result->minimum >= 4 && second && !distinct) {
      result->keys.x[0] = first >> 8;
      result->keys.y[0] = first & 255;
      result->keys.x[1] = second >> 8;
      result->keys.y[1] = second & 255;
      result->gap = 3;
    }
    if (common.size() >= 4 && result->keys.count == 1) {
      int child = result->nodes[0].child;
      if (!result->nodes[child].sibling)
        result->single_lead = result->nodes[child].byte;
      // A short uniform dictionary needs no failure links. Restarting
      // after a rejected candidate costs at most 32 trie transitions.
      if (result->single_lead >= 0 && result->minimum == result->maximum &&
          result->maximum <= base::size(result->prefix) &&
          result->nodes.size() < 1024) {
        result->prepare_uniform(child);
        return result;
      }
      result->gap = common.size() - 1;
      result->anchor = static_cast<unsigned char>(common.back()) | 32;
    }
    if (result->nodes.size() >= 1024 && result->maximum <= 32) {
#ifdef REXC_DETAIL_AVX2
      for (unsigned c = 0; c < 256; ++c)
        if (result->alphabet[c]) result->mask[c & 15] |= 1u << (c >> 5);
#endif
      auto& table = result->dense;
      table.push_back(0);
      // Reserve column zero for all bytes outside the dictionary.
      int stride = 1;
      for (int i = 0; i < 256; ++i)
        if (result->alphabet[i]) {
#ifdef REXC_DETAIL_NEON
          if (stride == 1) result->low = i;
          result->high = i;
#endif
          result->columns[i] = static_cast<unsigned char>(stride++);
        }
      if (stride == 257) {
        stride = 256;
        for (int i = 0; i < 256; ++i)
          result->columns[i] = static_cast<unsigned char>(i);
      }
      // Visit only internal nodes in the first three levels.
      auto visit = [&](auto&& self, int parent) -> void {
        for (int q = result->nodes[parent].child; q;
             q = result->nodes[q].sibling) {
          auto& n = result->nodes[q];
          if (!n.child) continue;
          if (n.depth == 3) {
            int degree = 0;
            for (int i = n.child; i && degree < 5; i = result->nodes[i].sibling)
              ++degree;
            if (degree < 5) continue;
          }
          if (table.size() > 256 * 2048) return;
          n.output = int(table.size());
          table.resize(table.size() + stride);
          for (int i = n.child; i; i = result->nodes[i].sibling)
            table[n.output + result->columns[result->nodes[i].byte]] = i;
          if (n.depth < 3) self(self, q);
        }
      };
      visit(visit, 0);
      // Short words admit a candidate at almost every byte. Fold the
      // first two trie steps into one load when the table costs at most
      // a quarter of the trie. A negative entry is a complete match.
      constexpr size_t cells = 256 * 256;
      if (result->minimum < 5 &&
          result->nodes.size() * sizeof(State) >= 4 * cells * sizeof(int)) {
        result->first_pair = base::make_box<int[]>(cells);
        for (unsigned c = 0; c < 256; ++c) {
          int first = result->root[c];
          if (!first) continue;
          auto row = result->first_pair.get() + c * 256;
          if (result->nodes[first].accepted) base::fill_n(row, 256, -1);
          for (int i = result->nodes[first].child; i;
               i = result->nodes[i].sibling) {
            auto& node = result->nodes[i];
            row[node.byte] = node.child ? i : -int(node.accepted);
          }
        }
      }
      return result;
    }
    result->link();
    // Small keyword sets fit in a compact two-level trie. Materialize
    // the first two transitions together when the prefix LUT saturates.
    if ((!result->keys.active() || result->keys.count >= 16) &&
        result->nodes.size() < 1024 &&
        base::none_of(result->nodes.begin(), result->nodes.end(),
                      [](auto& n) { return n.depth == 1 && n.priority; })) {
      result->pairs = base::make_box<PairTable>();
      for (unsigned a = 0; a < 256; ++a)
        if (auto q = result->root[a])
          for (auto i = result->nodes[q].child; i; i = result->nodes[i].sibling)
            (*result->pairs)[(a << 8) | result->nodes[i].byte] = uint16_t(i);
    }
    return result;
  }

  Capture paired(View text, size_t pos) const {
    for (; pos + 1 < text.size(); ++pos) {
      auto q = fast_pair(text[pos], text[pos + 1]);
      int best = 0;
      for (size_t j = pos + 2; q; ++j) {
        if (nodes[q].priority &&
            (!best || nodes[q].priority < nodes[best].priority))
          best = q;
        if (!nodes[q].child || j == text.size()) break;
        q = edge(q, text[j]);
      }
      if (best) return text.substr(pos, nodes[best].depth);
    }
    return {};
  }

  template <bool Filter>
#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
  // Stabilize the alignment of the reverse alphabet scan on Apple Silicon.
  [[gnu::aligned(32)]]
#endif
  [[gnu::noinline]] Capture indexed(View text, size_t pos) const {
    auto data = reinterpret_cast<const unsigned char*>(text.data());
    if (minimum > text.size()) return {};
    auto last = text.size() - minimum;
    size_t known = pos;
    while (pos <= last) {
      if constexpr (Filter) {
#if defined(REXC_DETAIL_AVX2) || defined(REXC_DETAIL_NEON)
        constexpr size_t block = sizeof(starts(data)) * 8;
        if (minimum >= 8 && pos >= known) {
#ifdef REXC_DETAIL_NEON
          size_t required = minimum >= 12 ? 12 : 8;
#else
          constexpr size_t required = 8;
#endif
          while (text.size() - pos >= block) {
            auto candidates = starts(data + pos);
            if (candidates) {
              pos += base::countr_zero(candidates);
              break;
            }
            pos += block - required + 1;
          }
          if (pos > last) break;
          known = pos;
        }
#endif
        auto end = pos + minimum;
        size_t i = end;
        while (i > known && alphabet[data[i - 1]]) --i;
        if (i > known) {
          pos = known = i;
#ifdef REXC_DETAIL_NEON
          // Reuse the checked suffix only in the scalar tail. Otherwise
          // keep pos == known so the next iteration can resume SIMD.
          if (text.size() - i < block) known = end;
#endif
          continue;
        }
        known = end;
      }
      size_t j = pos + 1;
      int q;
      if (!Filter && first_pair && j < text.size()) {
        q = first_pair[(unsigned(data[pos]) << 8) | data[j++]];
        if (q < 0) return text.substr(pos, size_t(-q));
      } else {
        q = root[data[pos]];
      }
      if constexpr (Filter) {
        // All mandatory bytes have already passed the alphabet filter.
        while (q && j < known) q = edge(q, data[j++]);
      }
      if (!q) {
        ++pos;
        continue;
      }
      for (; j < text.size(); ++j) {
        if (!nodes[q].child || !alphabet[data[j]]) break;
        int next = edge(q, data[j]);
        if (!next) break;
        q = next;
      }
      auto length = nodes[q].accepted;
      if (length) return text.substr(pos, length);
      ++pos;
    }
    return {};
  }

  Capture run(View text, Mode mode, size_t pos) const {
    if (pairs && mode == Mode::search) return paired(text, pos);
    if (!dense.empty() && mode == Mode::search)
      return minimum >= 5 && text.size() / 2 >= minimum
                 ? indexed<true>(text, pos)
                 : indexed<false>(text, pos);
    if (single_lead >= 0 && mode == Mode::search) {
      pos = word_initial(text, pos, char(single_lead));
      if (pos == View::npos) return {};
      if (stem) return search_uniform(text, pos);
    }
    int q = 0, best = 0;
    unsigned budget = 4;
    size_t start = View::npos;
    for (; pos < text.size(); ++pos) {
      if (!q && mode == Mode::search && budget && keys.active()) {
        if (text.size() - pos <= gap) break;
        auto hit = gap == 1 ? keys.next(text, pos)
                   : keys.count == 2
                       ? keys.next<3>(text, pos)
                       : scan_pair<false, true>(text, pos, text.size() - 1 - gap,
                                                keys.x[0], anchor, gap);
        if (hit == View::npos) break;
        // On dense candidate streams continue in the trie alone.
        if (keys.count > 2 && hit - pos < 16) --budget;
        pos = hit;
      }
      auto c = static_cast<unsigned char>(text[pos]);
      if (mode == Mode::search)
        q = advance(q, c);
      else {
        q = edge(q, c);
        if (!q) break;
        if (mode == Mode::full) continue;
      }
      int found =
          mode == Mode::search ? nodes[q].output : (nodes[q].priority ? q : 0);
      if (found) {
        size_t at = pos + 1 - nodes[found].depth;
        if (at < start ||
            (at == start && nodes[found].priority < nodes[best].priority)) {
          start = at;
          best = found;
        }
      }
      if (best && pos + 1 - nodes[q].depth > start) break;
    }
    if (mode == Mode::full)
      return q && nodes[q].priority ? Capture(text) : Capture{};
    return best ? Capture(text.substr(start, nodes[best].depth)) : Capture{};
  }
};

}  // namespace rexc::detail

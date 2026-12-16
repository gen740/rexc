#pragma once
#include <memory>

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
    unsigned char byte = 0;
  };

  PairKeys keys;
  // A shared folded prefix lets the filter test two separated bytes.
  // Verification still follows the exact, case-sensitive trie.
  size_t gap = 1;
  unsigned char anchor = 0;
  int single_lead = -1;
  int root[256]{};
  std::vector<std::uint16_t> pairs;

  int fast_pair(unsigned char a, unsigned char b) const {
    return pairs[(unsigned(a) << 8) | b];
  }

  std::vector<State> nodes{State{}};

  // Small maximum depth bounds the cost of restarting at each
  // candidate. In that case use dense rows near the root in place
  // of failure links and skip windows containing absent bytes.
  std::vector<int> dense;
  unsigned char columns[256]{};
  size_t minimum = View::npos, maximum = 0;
  bool alphabet[256]{};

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

  void insert(View literal, int priority) {
    minimum = std::min(minimum, literal.size());
    maximum = std::max(maximum, literal.size());
    if (literal.size() < 2)
      keys.count = PairKeys::capacity + 1;
    else
      keys.add((unsigned char)literal[0], (unsigned char)literal[1]);
    int q = 0;
    for (unsigned char c : literal) {
      int next = edge(q, c);
      if (!next) {
        next = int(nodes.size());
        State t;
        t.depth = nodes[q].depth + 1;
        t.byte = c;
        t.sibling = nodes[q].child;
        nodes.push_back(t);
        alphabet[c] = true;
        nodes[q].child = next;
        if (!q) root[c] = next;
      }
      q = next;
    }
    if (!nodes[q].priority) nodes[q].priority = priority;
  }

  void link() {
    std::vector<int> queue{0};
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

 public:
  size_t min_width() const { return minimum; }

  // A strict syntax subset. All other input goes to the ordinary parser,
  // including malformed wrappers, escaped metacharacters and empty branches.
  static bool supported(View pattern) {
    if (pattern.size() < 64 || pattern.size() > 8 * 1024 * 1024 ||
        pattern.find('|') == View::npos)
      return false;
    if (pattern.size() < 256 &&
        std::count(pattern.begin(), pattern.end(), '|') < 8)
      return false;
    return literals(pattern, [](View) { return true; });
  }

  // Both compact alternatives and the trie accept the same strict
  // language. Consumers must discard partial output on failure.
  static bool literals(View pattern, auto append) {
    static constexpr auto special = [] {
      std::array<bool, 256> mask{};
      for (unsigned char c : View(R"(\.[]()^$*+?{})")) mask[c] = true;
      return mask;
    }();
    for (;;) {
      auto end = pattern.find('|');
      auto part = pattern.substr(0, end);
      if (part.starts_with("(?:") && part.ends_with(')'))
        part = part.substr(3, part.size() - 4);
      if (part.empty()) return false;
      for (unsigned char c : part)
        if (special[c]) return false;
      if (!append(part)) return false;
      if (end == View::npos) return true;
      pattern.remove_prefix(end + 1);
    }
  }

  static std::unique_ptr<Dictionary> parse(View pattern) {
    if (!supported(pattern)) return {};
    auto result = std::make_unique<Dictionary>();
    result->nodes.reserve(std::min<size_t>(pattern.size() / 2, 512 * 1024));
    View common;
    for (int rank = 1;; ++rank) {
      auto end = pattern.find('|');
      auto part = pattern.substr(0, end);
      if (part.starts_with("(?:") && part.ends_with(')'))
        part = part.substr(3, part.size() - 4);
      if (rank == 1)
        common = part.substr(0, 8);
      else if (common.size() >= 4) {
        size_t n = 0;
        while (n < std::min(common.size(), part.size()) &&
               (common[n] | 32) == (part[n] | 32))
          ++n;
        common = common.substr(0, n);
      }
      result->insert(part, rank);
      if (end == View::npos) break;
      pattern.remove_prefix(end + 1);
    }
    if (common.size() >= 4 && result->keys.count == 1) {
      int child = result->nodes[0].child;
      if (!result->nodes[child].sibling)
        result->single_lead = result->nodes[child].byte;
      result->gap = common.size() - 1;
      result->anchor = static_cast<unsigned char>(common.back()) | 32;
    }
    if (result->nodes.size() >= 1024 && result->maximum <= 32) {
      auto& table = result->dense;
      table.push_back(0);
      // Reserve column zero for all bytes outside the dictionary.
      int stride = 1;
      for (int i = 0; i < 256; ++i)
        if (result->alphabet[i])
          result->columns[i] = static_cast<unsigned char>(stride++);
      if (stride == 257) {
        stride = 256;
        for (int i = 0; i < 256; ++i)
          result->columns[i] = static_cast<unsigned char>(i);
      }
      for (auto& n : result->nodes) {
        if (n.depth > 3 || !n.depth || !n.child) continue;
        if (n.depth == 3) {
          int degree = 0;
          for (int i = n.child; i; i = result->nodes[i].sibling) ++degree;
          if (degree < 5) continue;
        }
        if (table.size() > 256 * 2048) break;
        n.output = int(table.size());
        table.resize(table.size() + stride);
        for (int i = n.child; i; i = result->nodes[i].sibling)
          table[n.output + result->columns[result->nodes[i].byte]] = i;
      }
      return result;
    }
    result->link();
    // Small keyword sets fit in a compact two-level trie. Materialize
    // the first two transitions together when the prefix LUT saturates.
    if ((!result->keys.active() || result->keys.count >= 16) &&
        result->nodes.size() < 1024 &&
        std::none_of(result->nodes.begin(), result->nodes.end(),
                     [](auto& n) { return n.depth == 1 && n.priority; })) {
      result->pairs.resize(65536);
      for (unsigned a = 0; a < 256; ++a)
        if (auto q = result->root[a])
          for (auto i = result->nodes[q].child; i; i = result->nodes[i].sibling)
            result->pairs[(a << 8) | result->nodes[i].byte] = std::uint16_t(i);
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

#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
  // Stabilize the alignment of the reverse alphabet scan on Apple Silicon.
  [[gnu::aligned(32)]]
#endif
  Capture indexed(View text, size_t pos) const {
    auto data = reinterpret_cast<const unsigned char*>(text.data());
    if (minimum > text.size()) return {};
    auto last = text.size() - minimum;
    // A short subject has too few candidate starts to amortize the
    // reverse alphabet check. Decide once before walking the trie.
    const bool filter = minimum >= 5 && text.size() / 2 >= minimum;
    size_t known = pos;
    while (pos <= last) {
      if (filter) {
        auto end = pos + minimum;
        size_t i = end;
        while (i > known && alphabet[data[i - 1]]) --i;
        if (i > known) {
          pos = known = i;
          continue;
        }
        known = end;
      }
      int q = root[data[pos]], best = 0;
      for (size_t j = pos + 1; q; ++j) {
        auto& n = nodes[q];
        if (n.priority && (!best || n.priority < nodes[best].priority)) best = q;
        if (!n.child || j == text.size()) break;
        q = edge(q, data[j]);
      }
      if (best) return text.substr(pos, nodes[best].depth);
      ++pos;
    }
    return {};
  }

  Capture run(View text, Mode mode, size_t pos) const {
    if (!pairs.empty() && mode == Mode::search) return paired(text, pos);
    if (!dense.empty() && mode == Mode::search) return indexed(text, pos);
    if (single_lead >= 0 && mode == Mode::search) {
      pos = sparse_byte(text, pos, char(single_lead));
      if (pos == View::npos) return {};
    }
    int q = 0, best = 0;
    unsigned budget = 4;
    size_t start = View::npos;
    for (; pos < text.size(); ++pos) {
      if (!q && mode == Mode::search && budget && keys.active()) {
        if (text.size() - pos <= gap) break;
        auto hit = gap == 1
                       ? keys.next(text, pos)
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

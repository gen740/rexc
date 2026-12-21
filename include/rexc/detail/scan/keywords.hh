#pragma once
#include <memory>
#include <string>

#include "../engine/run.hh"
#include "scan.hh"
#include "word_runs.hh"

namespace rexc::detail {

// A dictionary of complete ASCII words. Every successful branch spans
// the entire token, so the only possible capture equals group zero.
class Keywords {
  struct Item {
    std::string text;
    size_t group;
    int next;

    View view() const { return text; }
  };

  int buckets[512]{};
  std::vector<Item> items;
  char suffix[2]{};
  static constexpr auto table = [] {
    std::array<bool, 256> t{};
    for (int i = 0; i < 128; ++i) t[i] = word(i);
    return t;
  }();

  static constexpr unsigned hash(View text) {
    return ((text.front() * 131u + text.back()) * 37u + text.size()) & 511;
  }

  struct Path {
    char bytes[32];
    size_t length = 0, group = 0;
    bool left = false, right = false, closed = false;
  };

  static constexpr bool collect(auto& plan, const auto& p, int pc, Path path,
                                auto byte, unsigned& budget, int depth,
                                int stop) {
    if (depth >= 64) return false;
    // Every path must reach the same exit. Encountering the program
    // accept before a requested subgraph exit invalidates the plan.
    for (; pc != stop; pc = p.code[pc].b) {
      if (!pc || !budget--) return false;
      auto n = p.code[pc];
      if (n.op == Op::alt)
        return n.a < pc && n.b < pc &&
               collect(plan, p, n.a, path, byte, budget, depth + 1, stop) &&
               collect(plan, p, n.b, path, byte, budget, depth + 1, stop);
      if (n.op == Op::boundary) {
        if (!path.length)
          path.left = true;
        else
          path.right = true;
      } else if (n.op == Op::save) {
        if (!path.length && !path.group && !(n.a & 1))
          path.group = n.a / 2;
        else if (path.length && path.group && size_t(n.a) == 2 * path.group + 1)
          path.closed = true;
        else
          return false;
      } else if (n.op == Op::byte && path.left && !path.closed && !path.right &&
                 path.length < sizeof(path.bytes)) {
        auto set = byte(n.a);
        if (set.words[2] || set.words[3]) return false;
        int count = std::popcount(set.words[0]) + std::popcount(set.words[1]);
        if (!count || count > 8) return false;
        for (int i = 0; i < 2; ++i)
          for (auto bits = set.words[i]; bits; bits &= bits - 1) {
            int c = 64 * i + std::countr_zero(bits);
            if (!table[c]) return false;
            path.bytes[path.length] = char(c);
            if (count > 1) {
              auto child = path;
              ++child.length;
              if (!collect(plan, p, n.b, child, byte, budget, depth + 1, stop))
                return false;
            }
          }
        if (count > 1) return true;
        ++path.length;
      } else
        return false;
    }
    if (!path.right || (path.group && !path.closed) || plan.size() >= 256)
      return false;
    return plan.insert(path);
  }

  size_t size() const { return items.size(); }

  bool insert(const Path& path) {
    View token(path.bytes, path.length);
    int& head = buckets[hash(token)];
    for (int i = head; i; i = items[i - 1].next)
      if (items[i - 1].text == token) return true;  // First alternative wins.
    items.push_back({std::string(token), path.group, head});
    head = int(items.size());
    return true;
  }

 public:
  static std::unique_ptr<Keywords> build(const Program& p, auto byte,
                                         int entry = -1, int stop = 0) {
    if (entry < 0) entry = p.entry;
    if (p.straight || p.code.size() < 16 ||
        (p.code[entry].op != Op::boundary && p.code[entry].op != Op::alt))
      return {};
    auto plan = std::make_unique<Keywords>();
    unsigned budget = 8192;
    if (!collect(*plan, p, entry, {}, byte, budget, 0, stop) ||
        plan->items.size() < 2)
      return {};
    auto word = plan->items.front().view();
    if (word.size() >= 2) {
      auto end = word.substr(word.size() - 2);
      if (std::all_of(plan->items.begin(), plan->items.end(),
                      [&](const auto& i) { return i.view().ends_with(end); }))
        std::copy_n(end.data(), 2, plan->suffix);
    }
    return plan;
  }

  Capture search(View s, size_t pos, size_t& group, auto boundary) const {
    if (s.size() < 32)
      return scan(*this, s, skip_partial(s, pos), group, boundary);

    struct Packet {
      size_t resume = 0;
      std::uint64_t bits = 0;
    } packet;

    return next(s, skip_partial(s, pos), group, packet, boundary);
  }

  // A dictionary entry equal to the entire input has both boundaries
  // by construction. Otherwise a shorter token may still occur inside.
  bool contains(View s, auto boundary) const {
    if (!s.empty() && s.size() <= sizeof(Path::bytes) && lookup(*this, s))
      return true;
    size_t group;
    return bool(search(s, 0, group, boundary));
  }

  // A previous keyword ends at a word boundary. Cache the word bytes of
  // the remaining packet across increments of a byte-mode iterator.
  Capture next(View s, size_t pos, size_t& group, [[maybe_unused]] auto& cursor,
               auto boundary) const {
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
    if (!suffix[0] && pos < s.size()) {
      for (;;) {
        if (!cursor.bits) {
          pos = std::max(pos, cursor.resume);
          if (s.size() - pos < 32) break;
          cursor.bits = WordRuns::mask(s.data() + pos);
          cursor.resume = pos + 32;
          if (!cursor.bits) continue;
        }
        auto lane = std::countr_zero(cursor.bits);
        auto start = cursor.resume - 32 + lane;
        pos = start + std::countr_one(cursor.bits >> lane);
        // Adding the lowest set bit clears this whole run on intersection.
        // A run touching the right edge may continue beyond the packet.
        cursor.bits &= cursor.bits + (std::uint64_t{1} << lane);
        if (pos == cursor.resume)
          while (pos < s.size() && table[static_cast<unsigned char>(s[pos])])
            ++pos;
        auto token = s.substr(start, pos - start);
        if (auto i = lookup(*this, token)) {
          if (!valid_edges(s, start, pos, boundary)) continue;
          group = items[i - 1].group ? items[i - 1].group : View::npos;
          return token;
        }
      }
    }
#endif
    return scan(*this, s, pos, group, boundary);
  }

  struct Frozen {
    struct Word {
      char bytes[32]{};
      size_t group, length;
      int next;

      constexpr View view() const { return {bytes, length}; }
    };

    int buckets[512]{};
    std::array<Word, 256> items{};
    int count = 0;

    constexpr size_t size() const { return count; }

    constexpr bool insert(const Path& path) {
      View token(path.bytes, path.length);
      int& head = buckets[hash(token)];
      for (int i = head; i; i = items[i - 1].next)
        if (items[i - 1].view() == token) return true;
      auto& w = items[count++];
      std::copy_n(path.bytes, path.length, w.bytes);
      w.group = path.group;
      w.length = path.length;
      w.next = head;
      head = count;
      return true;
    }

    constexpr Frozen(const auto& p, auto byte, int entry = -1, int stop = 0) {
      if (entry < 0) entry = p.entry;
      unsigned budget = 8192;
      if (p.code.size() < 16 ||
          (p.code[entry].op != Op::boundary && p.code[entry].op != Op::alt) ||
          !collect(*this, p, entry, {}, byte, budget, 0, stop))
        count = 0;
    }

    constexpr Capture search(View s, size_t pos, size_t& group,
                             auto boundary) const {
      return scan(*this, s, skip_partial(s, pos), group, boundary);
    }
  };

 private:
  // A search offset may fall inside a token. An iterator already resumes
  // at the end of a complete token.
  static constexpr size_t skip_partial(View s, size_t pos) {
    if (pos && pos < s.size() && table[static_cast<unsigned char>(s[pos - 1])])
      while (pos < s.size() && table[static_cast<unsigned char>(s[pos])]) ++pos;
    return pos;
  }

  static constexpr bool valid_edges(View s, size_t start, size_t end,
                                    auto boundary) {
    return (!start || !(s[start - 1] & 128) || boundary(start)) &&
           (end == s.size() || !(s[end] & 128) || boundary(end));
  }

  static constexpr int lookup(const auto& plan, View token) {
    for (int i = plan.buckets[hash(token)]; i; i = plan.items[i - 1].next)
      if (plan.items[i - 1].view() == token) return i;
    return 0;
  }

  static constexpr Capture scan(const auto& plan, View s, size_t pos,
                                size_t& group, auto boundary) {
    group = View::npos;
    auto ascii = [&](size_t i) {
      return table[static_cast<unsigned char>(s[i])];
    };
    while (pos < s.size()) {
      if constexpr (requires { plan.suffix; }) {
        // A complete keyword must finish at a word boundary. Rewind at
        // most once per token, then reuse the ordinary hash and boundary
        // checks for the complete token, including non-ASCII neighbours.
        if (plan.suffix[0]) {
          if (s.size() - pos < 2) break;
          auto hit = scan_pair<false>(s, pos, s.size() - 2, plan.suffix[0],
                                      plan.suffix[1], 1);
          if (hit == View::npos) break;
          while (hit > pos && ascii(hit - 1)) --hit;
          pos = hit;
        }
      }
      if (!ascii(pos)) {
        ++pos;
        continue;
      }
      size_t start = pos++;
      while (pos < s.size() && ascii(pos)) ++pos;
      auto text = s.substr(start, pos - start);
      if (auto i = lookup(plan, text)) {
        auto& item = plan.items[i - 1];
        if (!valid_edges(s, start, pos, boundary)) continue;
        group = item.group ? item.group : View::npos;
        return text;
      }
    }
    return {};
  }
};

}  // namespace rexc::detail

#pragma once
#include <memory>
#include <string>

#include "../engine/run.hh"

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
                                auto byte, unsigned& budget, int depth) {
    if (depth >= 64) return false;
    for (; pc; pc = p.code[pc].b) {
      if (!budget--) return false;
      auto n = p.code[pc];
      if (n.op == Op::alt)
        return n.a < pc && n.b < pc &&
               collect(plan, p, n.a, path, byte, budget, depth + 1) &&
               collect(plan, p, n.b, path, byte, budget, depth + 1);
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
              if (!collect(plan, p, n.b, child, byte, budget, depth + 1))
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
  static std::unique_ptr<Keywords> build(const Program& p, auto byte) {
    if (p.straight || p.code.size() < 16 ||
        (p.code[p.entry].op != Op::boundary && p.code[p.entry].op != Op::alt))
      return {};
    auto plan = std::make_unique<Keywords>();
    unsigned budget = 8192;
    if (!collect(*plan, p, p.entry, {}, byte, budget, 0) ||
        plan->items.size() < 2)
      return {};
    return plan;
  }

  Capture search(View s, size_t pos, size_t& group, auto boundary) const {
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

    constexpr Frozen(const auto& p, auto byte) {
      unsigned budget = 8192;
      if (p.code.size() < 16 ||
          (p.code[p.entry].op != Op::boundary &&
           p.code[p.entry].op != Op::alt) ||
          !collect(*this, p, p.entry, {}, byte, budget, 0))
        count = 0;
    }

    constexpr Capture search(View s, size_t pos, size_t& group,
                             auto boundary) const {
      return scan(*this, s, pos, group, boundary);
    }
  };

 private:
  static constexpr Capture scan(const auto& plan, View s, size_t pos,
                                size_t& group, auto boundary) {
    group = View::npos;
    auto ascii = [&](size_t i) {
      return table[static_cast<unsigned char>(s[i])];
    };
    if (pos && pos < s.size() && ascii(pos - 1))
      while (pos < s.size() && ascii(pos)) ++pos;
    while (pos < s.size()) {
      if (!ascii(pos)) {
        ++pos;
        continue;
      }
      size_t start = pos++;
      while (pos < s.size() && ascii(pos)) ++pos;
      auto text = s.substr(start, pos - start);
      for (int i = plan.buckets[hash(text)]; i; i = plan.items[i - 1].next) {
        auto& item = plan.items[i - 1];
        if (item.view() != text) continue;
        if ((start && (s[start - 1] & 128) && !boundary(start)) ||
            (pos < s.size() && (s[pos] & 128) && !boundary(pos)))
          break;
        group = item.group ? item.group : View::npos;
        return text;
      }
    }
    return {};
  }
};

}  // namespace rexc::detail

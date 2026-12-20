#pragma once
#include "scalar_words.hh"
#include "unicode_set.hh"

namespace rexc::unicode::impl {

// A start-anchored chain has no competing starts. Each greedy loop must
// either end the chain or have a mandatory, disjoint successor. Assertions
// after a loop could require giving a character back, so reject them.
struct ScalarChain {
  static bool supports(const detail::Program& p, const Alphabet& a) {
    using detail::Op;
    auto head = p.code[p.entry];
    if (a.mixed || a.sets.size() > detail::limit || head.op != Op::begin ||
        head.a || p.names.size() < 2 || p.names.size() > detail::inline_slots ||
        p.code.size() > detail::limit)
      return false;
    return deterministic(p, a, head.b);
  }

  // With a mandatory literal prefix, no unbounded run may cross
  // another possible start. This bounds the work between candidates.
  static bool deterministic(const detail::Program& p, const Alphabet& a,
                            int entry, int marker = -1) {
    using detail::Op;
    for (int pc = entry; pc; pc = p.code[pc].b) {
      auto n = p.code[pc];
      if (marker >= 0 && n.op == Op::boundary) return false;
      if (n.op == Op::byte || n.op == Op::save || n.op == Op::boundary ||
          n.op == Op::end)
        continue;
      if (n.op != Op::alt) return false;
      auto body = p.code[n.a];
      if (body.op != Op::byte || body.b != pc) return false;
      if (marker >= 0 && a.sets[body.a].has(marker)) return false;
      int next = n.b;
      while (p.code[next].op == Op::save) next = p.code[next].b;
      if (!next) continue;
      auto exit = p.code[next];
      if (exit.op != Op::byte ||
          !disjoint(a.sets[body.a].spans, a.sets[exit.a].spans))
        return false;
    }
    return true;
  }

  // Two-byte UTF-8 sequences cover the first 2,048 scalar values.
  // Use a compact bitmap there, retaining interval lookup for the rest.
  using Page = std::array<std::uint64_t, 32>;

  struct Class : Page {
    unsigned char ascii[256]{};
  };

  std::vector<Class> pages;

  // Each action describes either a tag/assertion or a required
  // run followed by an optional greedy loop over the same predicate.
  struct Action {
    detail::Op op;
    int id, literal = -1;
    unsigned minimum = 0;
    bool loop = false, printable = false;
    unsigned char capture = 0;
    std::uint32_t complete = 0;
  };

  std::vector<Action> actions;
  bool named = false;
  std::uint64_t excluded = 0;
  detail::Bits heads;

  // The first eight bytes of eight mandatory scalars cannot contain
  // an excluded ASCII byte, including inside a multibyte encoding.
  bool rejects_prefix(View s) const {
    if (!s.empty() && static_cast<unsigned char>(s.front()) < 128 &&
        !heads.has(static_cast<unsigned char>(s.front())))
      return true;
    if (!excluded || s.size() < 8) return false;
    std::uint64_t v;
    std::memcpy(&v, s.data(), 8);
    v ^= excluded;
    return (v - 0x0101010101010101ULL) & ~v & 0x8080808080808080ULL;
  }

  ScalarChain(const detail::Program& p, const Alphabet& a, int entry = -1)
      : pages(a.sets.size()) {
    using detail::Op;
    // Most short chains need one action per instruction at most.
    // Long sequences often collapse to just a few runs.
    actions.reserve(std::min<size_t>(p.code.size(), 32));
    for (size_t i = 1; i < p.names.size(); ++i) named |= p.names[i].length != 0;
    for (int pc = entry < 0 ? p.code[p.entry].b : entry; pc;) {
      auto n = p.code[pc];
      if (n.op != Op::byte && n.op != Op::alt) {
        actions.push_back({n.op, n.a});
        pc = n.b;
        continue;
      }
      int id = n.op == Op::alt ? p.code[n.a].a : n.a;
      Action run{Op::byte, id};
      auto& spans = a.sets[id].spans;
      if (spans.size() == 1 && spans.front().lo == spans.front().hi &&
          spans.front().hi < 128)
        run.literal = spans.front().lo;
      while (p.code[pc].op == Op::byte && p.code[pc].a == id) {
        ++run.minimum;
        pc = p.code[pc].b;
      }
      if (p.code[pc].op == Op::alt && p.code[p.code[pc].a].a == id) {
        run.loop = true;
        pc = p.code[pc].b;
      }
      // A capture enclosing just this run needs no separate tag
      // instructions or temporary opening offset.
      if (!actions.empty() && actions.back().op == Op::save &&
          !(actions.back().id & 1) && p.code[pc].op == Op::save &&
          p.code[pc].a == actions.back().id + 1) {
        run.capture = actions.back().id / 2;
        actions.pop_back();
        pc = p.code[pc].b;
      }
      actions.push_back(run);
    }
    // Optional runs contribute possible starts up to the first
    // mandatory scalar. A nullable chain cannot reject any lead.
    if (!p.min_bytes)
      heads.invert();
    else {
      for (const auto& action : actions) {
        if (action.op != Op::byte) continue;
        for (int i = 0; i < 2; ++i)
          heads.words[i] |= a.sets[action.id].ascii.words[i];
        if (action.minimum) break;
      }
    }
    for (auto action : actions) {
      if (action.op == Op::save) continue;
      if (action.op == Op::byte && action.minimum >= 8) {
        for (unsigned c : {' ', '\t', ',', ';', ':', '/'})
          if (!a.sets[action.id].ascii.has(c)) {
            excluded = c * 0x0101010101010101ULL;
            break;
          }
      }
      break;
    }
    for (size_t i = 0; i < pages.size(); ++i) {
      auto& page = pages[i];
      for (int c = 0; c < 128; ++c) page.ascii[c] = a.sets[i].ascii.has(c);
      for (auto span : a.sets[i].spans) {
        if (span.lo >= 2048) break;
        int last = std::min(span.hi, 2047);
        for (int j = span.lo / 64; j <= last / 64; ++j) {
          int lo = std::max(0, span.lo - j * 64);
          int hi = std::min(63, last - j * 64);
          page[j] |=
              (~std::uint64_t(0) << lo) & (~std::uint64_t(0) >> (63 - hi));
        }
      }
    }
    for (auto& run : actions) {
      if (run.op != Op::byte || (!run.loop && run.minimum < 4) ||
          run.literal >= 0)
        continue;
      if (!run.loop && run.minimum >= 8)
        run.printable =
            std::all_of(pages[run.id].ascii + 33, pages[run.id].ascii + 128,
                        [](unsigned char c) { return c != 0; });
      const auto& page = pages[run.id];
      for (unsigned i = 2; i < 32; i += 2)
        if ((page[i] & page[i + 1]) == ~std::uint64_t(0))
          run.complete |= 3u << i;
    }
  }

  static int read(View s, size_t& pos) {
    auto c = static_cast<unsigned char>(s[pos]);
    if (c < 128) {
      ++pos;
      return c;
    }
    if (c >= 194 && c < 224 && pos + 1 < s.size()) {
      unsigned b = static_cast<unsigned char>(s[pos + 1]);
      if ((b & 192) == 128) {
        pos += 2;
        return ((c & 31) << 6) | (b & 63);
      }
    }
    return utf8::impl::scalar(s, pos);
  }

  template <bool Indexed = false>
  bool match(const Alphabet& a, View s, bool full, detail::Capture* out,
             const ScalarIndex* indexes = nullptr) const {
    size_t pos = 0;
    return consume<Indexed>(a, s, pos, full, out, indexes);
  }

  template <bool Indexed>
  bool consume(const Alphabet& a, View s, size_t& pos, bool full,
               detail::Capture* out, const ScalarIndex* indexes) const {
    using detail::Op;
    size_t begin[detail::inline_slots]{};

    for (auto& action : actions) {
      if (!Indexed && action.op == Op::save) {
        if (!out) continue;
        auto i = action.id / 2;
        if (action.id & 1)
          out[i] = s.substr(begin[i], pos - begin[i]);
        else
          begin[i] = pos;
      } else if (action.op == Op::end) {
        if (pos != s.size() && (!action.id || s[pos] != '\n')) return false;
      } else if (!Indexed && action.op == Op::boundary) {
        int left = pos ? utf8::impl::previous(s, pos).value : -1;
        auto next = pos;
        int right = pos < s.size() ? read(s, next) : -1;
        if (ScalarWords::member(left) == ScalarWords::member(right))
          return false;
      } else {
        bool loop = action.loop;
        int id = action.id;
        unsigned required = action.minimum;
        size_t first = pos;
        if (action.literal >= 0) {
          while (pos < s.size() && (loop || pos - first < required) &&
                 s[pos] == action.literal)
            ++pos;
          if (pos - first < required) return false;

          if (!Indexed && out && action.capture)
            out[action.capture] = s.substr(first, pos - first);
          continue;
        }
        const auto& page = pages[id];
        if (action.printable) {
          while (required >= 8 && s.size() - pos >= 8) {
            std::uint64_t v;
            std::memcpy(&v, s.data() + pos, 8);
            if ((v | (v - 0x2121212121212121ULL)) & 0x8080808080808080ULL) break;
            pos += 8;
            required -= 8;
          }
          if (!required) {
            if (!Indexed && out && action.capture)
              out[action.capture] = s.substr(first, pos - first);
            continue;
          }
        }
        do {
          if (pos == s.size()) {
            if (required) return false;
            break;
          }
          auto lead = static_cast<unsigned char>(s[pos]);
          if (loop && lead < 128) {
            auto begin_run = pos;
            while (pos < s.size() &&
                   page.ascii[static_cast<unsigned char>(s[pos])])
              ++pos;
            required -= std::min<size_t>(required, pos - begin_run);
            if (pos < s.size() && static_cast<unsigned char>(s[pos]) >= 128)
              continue;
            if (required) return false;
            break;
          }
          // Two complete pages admit either leading byte and any valid
          // continuation. Check both bytes in one load.
          if (action.complete && lead >= 194 && lead < 224 &&
              (action.complete >> (lead - 192) & 1)) {
            auto begin_run = pos;
            auto end = loop ? s.size() : std::min(s.size(), pos + 2 * required);
            // Four adjacent two-byte scalars with the same lead pair
            // can share a single check of all eight byte ranges.
            if constexpr (std::endian::native == std::endian::little) {
              constexpr auto lanes = 0x0001000100010001ULL;
              auto expected = (0x8000u | (lead & ~1u)) * lanes;
              while (end - pos >= 8) {
                std::uint64_t bytes;
                std::memcpy(&bytes, s.data() + pos, sizeof(bytes));
                if (auto different = (bytes & (0xc0feu * lanes)) ^ expected) {
                  pos += (std::countr_zero(different) / 16) * 2;
                  break;
                }
                pos += 8;
              }
            }
            while (end - pos >= 2) {
              std::uint16_t pair;
              std::memcpy(&pair, s.data() + pos, sizeof(pair));
              if constexpr (std::endian::native == std::endian::big)
                pair = (pair >> 8) | (pair << 8);
              if ((pair & 0xc0feu) != (0x8000u | (lead & ~1u))) break;
              pos += 2;
            }
            if (pos != begin_run) {
              required -= std::min<size_t>(required, (pos - begin_run) / 2);
              if (pos < s.size() && static_cast<unsigned char>(s[pos]) < 128 &&
                  !page.ascii[unsigned(s[pos])]) {
                if (required) return false;
                break;
              }
              continue;
            }
          }
          size_t next = pos;
          int c = read(s, next);
          bool accepts = c >= 0 && (c < 2048  ? (page[c / 64] >> (c % 64)) & 1
                                    : Indexed ? indexes[id].has(c)
                                              : a.sets[id].has(c));
          if (!accepts) {
            if (required) return false;
            break;
          }
          pos = next;

          if (required) --required;
        } while (loop || required);
        if (!Indexed && out && action.capture)
          out[action.capture] = s.substr(first, pos - first);
      }
    }
    if (full && pos != s.size()) return false;
    if (out) out[0] = s.substr(0, pos);
    return true;
  }
};

}  // namespace rexc::unicode::impl

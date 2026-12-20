#pragma once
#include <algorithm>
#include <optional>

#include "lazy.hh"
#include "sequence.hh"

namespace rexc::detail {

enum class Mode { full, prefix, search };
using Capture = std::optional<View>;

// A sample is only a hint. Every jump below checks the actual input and
// the machine state at both ends of a complete period.
inline size_t sample_period(View s) {
  if (s.size() < 16) return 0;
  if (s[0] == s[1] && s[0] == s[15] && !std::memcmp(s.data(), s.data() + 1, 15))
    return 1;
  if (s.size() < 64) return 0;
  auto ptr = s.data() + s.size() / 2;
  for (size_t i = 1; i <= 16; ++i)
    if (*ptr == ptr[i] && !std::memcmp(ptr, ptr + i, 16)) return i;
  return 0;
}

// A short, repeating prefix favors the state-cycle path. Callers still
// verify every repeated block and its transitions before skipping it.
inline size_t prefix_period(View s, size_t probe = 16) {
  if (s.size() < 64 || s.size() - 64 < probe) return 0;
  auto ptr = s.data();
  size_t period = 1;
  while (period <= 64) {
    auto found =
        static_cast<const char*>(std::memchr(ptr + period, *ptr, 65 - period));
    if (!found) return 0;
    period = size_t(found - ptr);
    if (!std::memcmp(ptr, found, probe)) break;
    ++period;
  }
  if (period > 64) return 0;
  return period;
}

inline size_t repeated_period(const auto& p, View s) {
  return s.size() >= 16 && !p.straight && !p.rows.empty() ? sample_period(s) : 0;
}

// A Boolean DFA has no offsets to maintain. Replaying identical bytes
// that return to the same state cannot change the result.
inline int run_state(const auto& p, View text, size_t period) {
  int state = 0;
  size_t i = 0;
  while (text.size() - i >= period) {
    int previous = state;
    size_t begin = i;
    do {
      auto c = static_cast<unsigned char>(text[i++]);
      state = p.edges[state * p.width + p.classes[c]];
    } while (i - begin < period);
    if (state == previous && text.size() - i >= 16 && text[i] == text[begin] &&
        text[i + 15] == text[begin + 15])
      i = begin + repeated_bytes(text.substr(begin), period);
  }
  while (i < text.size()) {
    auto c = static_cast<unsigned char>(text[i++]);
    state = p.edges[state * p.width + p.classes[c]];
  }
  return state;
}

constexpr int test_state(const auto& p, View text) {
  if (!std::is_constant_evaluated())
    if (auto period = repeated_period(p, text))
      return run_state(p, text, period);
  int state = 0;
  for (unsigned char c : text) state = p.edges[state * p.width + p.classes[c]];
  return state;
}

constexpr bool test(const auto& p, View text) {
  return p.rows[test_state(p, text)].accept;
}

// A long captured hit should not require a second full pass. If no
// state can reach acceptance on the last two classes, reject immediately.
// Bound the probe independently of both input and program size.
constexpr bool reject_suffix(const auto& p, View s, int required) {
  // Cap a required-byte probe so a long hit is never scanned twice.
  if (required >= 0 && s.size() <= 512)
    return s.find(char(required)) == View::npos;
  if (s.size() >= 2 && p.rows.size() <= 16 && !p.rows.empty()) {
    auto a = p.classes[static_cast<unsigned char>(s[s.size() - 2])];
    auto b = p.classes[static_cast<unsigned char>(s.back())];
    for (size_t i = 0; i < p.rows.size(); ++i) {
      auto src = p.edges[i * p.width + a];
      if (p.rows[p.edges[src * p.width + b]].accept) return false;
    }
    return true;
  }
  return false;
}

constexpr bool reject_captures(const auto& p, View s, int required, auto test) {
  if (reject_suffix(p, s, required)) return true;
  // A speculative rejection must not build a deferred verifier or run
  // a second Thompson pass before extracting the captures.
  return required < 0 && s.size() <= 64 && !p.rows.empty() && !test();
}

// A single path has fixed width. Capture offsets are independent of input,
// so materialize the views only after verifying a window.
constexpr void straight_match(const auto& p, View text, Mode mode, size_t start,
                              Capture* out, Filter filter) {
  if (text.size() < p.length || (mode == Mode::full && text.size() != p.length))
    return;
  auto last = mode == Mode::search ? text.size() - p.length : 0;
  for (size_t i = start; i <= last; ++i) {
    if (mode == Mode::search) {
      i = filter.next(text, i, last);
      if (i == View::npos) return;
    }
    size_t pos = i;
    int pc = p.entry;
    while (pc) {
      auto n = p.code[pc];
      if (n.op == Op::byte &&
          !p.sets[n.a].has(static_cast<unsigned char>(text[pos++])))
        break;
      if ((n.op == Op::begin && pos != 0) ||
          (n.op == Op::end && pos != text.size()))
        break;
      pc = n.b;
    }
    if (pc) continue;
    out[0] = text.substr(i, p.length);
    if (p.names.size() > 1) {
      size_t opens[Names::compact]{};
      pos = i;
      for (int j = p.entry; j; j = p.code[j].b) {
        auto n = p.code[j];
        if (n.op == Op::byte) ++pos;
        if (n.op == Op::save) {
          if (!valid_tag(n.a, p.names.size()) ||
              size_t(n.a) / 2 >= std::size(opens))
            throw Error{0, "invalid straight tag"};
          auto id = n.a / 2;
          if (n.a % 2 == 0)
            opens[id] = pos;
          else
            out[id] = text.substr(opens[id], pos - opens[id]);
        }
      }
    }
    return;
  }
}

// A single repeated class can be scanned in runs without a thread list.
constexpr void scan_class(const auto& set, size_t minimum, View text, Mode mode,
                          size_t start, Capture* out) {
  while (start <= text.size()) {
    size_t end = start;
    while (end < text.size() && set.has(static_cast<unsigned char>(text[end])))
      ++end;
    if (end - start >= minimum && (mode != Mode::full || end == text.size())) {
      out[0] = text.substr(start, end - start);
      return;
    }
    if (mode != Mode::search || end == text.size()) return;
    start = end + 1;
  }
}

constexpr void scan_run(const auto& p, View text, Mode mode, size_t start,
                        Capture* out) {
  scan_class(p.sets[p.run_set], p.minimum, text, mode, start, out);
}

// The ordered runner alternates between two banks of capture boundaries.
constexpr size_t bank_words(size_t lanes, size_t slots) {
  return 2 * lanes * (2 * slots);
}

// Ordered Thompson simulation. The first path reaching an instruction
// dominates all later paths there, including starts at later offsets.
template <class P, size_t Capacity = limit, size_t Groups = Names::compact,
          size_t Bank = 0, bool TrackCaptures = true>
struct Runner {
  const P& p;
  View text;
  Mode mode;
  size_t* banks;
  Capture* output;
  size_t stride;
  size_t pos;
  int pending[2][Capacity];
  size_t visited[Capacity];
  int bank = 0, count = 0;
  bool found = false;

  constexpr size_t bank_size() const { return Bank ? Bank : p.code.size(); }

  // pending is write-before-read. Only the live PCs need a visit stamp.
  constexpr Runner(const P& program, View input, Mode operation, size_t* scratch,
                   Capture* out, size_t start)
      : p(program),
        text(input),
        mode(operation),
        banks(scratch),
        output(out),
        stride(TrackCaptures ? 2 * p.names.size() : 2),
        pos(start) {
    std::fill_n(visited, p.code.size(), size_t{0});
  }

  constexpr bool visit(int pc, size_t* regs) {
    if (visited[pc] == pos + 1) return false;
    visited[pc] = pos + 1;
    auto n = p.code[pc];
    switch (n.op) {
      case Op::accept:
        if (mode == Mode::full && pos != text.size()) return false;
        found = true;
        output[0] = text.substr(regs[0], pos - regs[0]);
        for (size_t i = 2; i < stride; i += 2) {
          if (regs[i] == View::npos || regs[i + 1] < regs[i] ||
              regs[i + 1] == View::npos)
            output[i / 2].reset();
          else
            output[i / 2] = text.substr(regs[i], regs[i + 1] - regs[i]);
        }
        return true;
      case Op::begin:
        return (pos == 0 || (n.a && text[pos - 1] == '\n')) && visit(n.b, regs);
      case Op::end:
        return (pos == text.size() || (n.a && text[pos] == '\n')) &&
               visit(n.b, regs);
      case Op::boundary: {
        bool left = pos && word(static_cast<unsigned char>(text[pos - 1]));
        bool right =
            pos < text.size() && word(static_cast<unsigned char>(text[pos]));
        return left != right && visit(n.b, regs);
      }
      case Op::lazy:
        return visit(n.b, regs) || visit(n.a, regs);
      case Op::alt:
        return visit(n.a, regs) || visit(n.b, regs);
      case Op::save: {
        if constexpr (!TrackCaptures) return visit(n.b, regs);
        if (!valid_tag(n.a, p.names.size())) throw Error{0, "invalid NFA tag"};
        auto old = regs[n.a];
        regs[n.a] = pos;
        bool stop = visit(n.b, regs);
        regs[n.a] = old;
        return stop;
      }
      case Op::byte:
        if (pos < text.size() &&
            p.sets[n.a].has(static_cast<unsigned char>(text[pos]))) {
          if (size_t(count) >= bank_size())
            throw Error{0, "pending thread limit exceeded"};
          std::copy_n(regs, stride,
                      banks + ((1 - bank) * bank_size() + count) * stride);
          pending[1 - bank][count++] = n.b;
        }
        return false;
      default:
        return false;
    }
  }

  // In a full match, once the ordered instruction list repeats on
  // identical input, each outgoing tag is either copied from a fixed
  // incoming slot or assigned the current position. If two consecutive
  // steps have the same per-slot deltas, that recurrence preserves the
  // deltas by induction. Never skip an assertion at a run boundary.
  struct Drift {
    bool known = false;
    std::uint64_t moving = 0;
  };

  // One extra phase for periodic runs. At least four slots per
  // thread are required in a captured match, so at most 16 threads fit.
  struct Phase {
    size_t pos = View::npos, period = 2;
    int count;
    int pc[16];
    size_t tags[64];
    Drift drift;
  };

  void advance_cycle(const int* pcs, const size_t* src, size_t* dst,
                     Drift& previous, size_t period) {
    auto last = previous;
    previous.known = false;
    for (int i = 0; i < count; ++i)
      if (pcs[i] != pending[1 - bank][i]) return;
    std::uint64_t moving = 0;
    for (size_t i = 0; i < count * stride; ++i) {
      if (src[i] == dst[i]) continue;
      if (src[i] == View::npos || dst[i] != src[i] + period) return;
      moving |= std::uint64_t{1} << i;
    }
    previous = {true, moving};
    if (!last.known || last.moving != moving) return;
    auto skip = repeated_bytes(text.substr(pos + 1 - period), period) - period;
    for (; moving; moving &= moving - 1) dst[std::countr_zero(moving)] += skip;
    pos += skip;
    previous.known = false;
  }

  void advance_run(int active, Drift& previous, Phase& phase) {
    if (pos && count == active && count * stride <= 64 &&
        text.size() - pos >= 3 && text[pos] == text[pos - 1] &&
        text[pos] == text[pos + 1]) {
      auto src = banks + bank * bank_size() * stride;
      auto dst = banks + (1 - bank) * bank_size() * stride;
      advance_cycle(pending[bank], src, dst, previous, 1);
      return;
    }
    previous.known = false;
    // Compare successive copies at one phase. The lookahead guarantees
    // identical context for assertions, even beside a non-periodic tail.
    size_t period = phase.period;
    if (text.size() - pos <= period || count > 16 || count * stride > 64 ||
        (phase.pos != View::npos && pos - phase.pos < period) ||
        pos + 1 < period || text[pos] != text[pos + period] ||
        std::memcmp(text.data() + pos + 1 - period, text.data() + pos + 1,
                    period))
      return;
    auto dst = banks + (1 - bank) * bank_size() * stride;
    if (phase.pos != View::npos && phase.pos == pos - period &&
        phase.count == count)
      advance_cycle(phase.pc, phase.tags, dst, phase.drift, period);
    else
      phase.drift.known = false;
    phase.pos = pos;
    phase.count = count;
    std::copy_n(pending[1 - bank], count, phase.pc);
    std::copy_n(dst, count * stride, phase.tags);
  }

  template <bool Jump = false, class Filter = Candidate>
  constexpr void run(Filter candidate) {
    constexpr bool scheduled = !std::is_same_v<Filter, Candidate>;
    static_assert(!scheduled || !Jump);
    size_t next_start = pos;
    [[maybe_unused]] Drift drift;
    [[maybe_unused]] Phase phase;
    if constexpr (Jump) phase.period = std::max<size_t>(2, sample_period(text));
    size_t initial[2 * Groups];
    std::fill_n(initial, stride, View::npos);
    for (;; ++pos) {
      if constexpr (scheduled) {
        // Earlier threads retain priority. Schedule each subsequent
        // candidate once, even while those threads are still consuming.
        if (!found && mode == Mode::search) {
          if (pos >= next_start) next_start = candidate.next(p, text, pos);
          if (!count) {
            if (next_start == View::npos) return;
            pos = next_start;
          }
        }
      } else if (!count && !found && mode == Mode::search) {
        pos = candidate.next(p, text, pos);
        if (pos == View::npos) return;
      }
      int active = count;
      count = 0;
      // A candidate suppresses new starts while higher priority paths
      // continue (e.g. the consuming arm of a greedy repetition).
      for (int i = 0; i < active; ++i)
        if (visit(pending[bank][i], banks + (bank * bank_size() + i) * stride))
          break;
      if (!found && (mode == Mode::search ? (!scheduled || pos == next_start)
                                          : pos == 0)) {
        initial[0] = pos;
        visit(p.entry, initial);
      }
      if (pos == text.size() || (!count && (found || mode != Mode::search)))
        return;
      if constexpr (Jump) advance_run(active, drift, phase);
      bank = 1 - bank;
    }
  }
};

// Boolean fallback for compact programs without a full DFA. Save edges
// are epsilon transitions here. Only the whole-match span has storage.
[[gnu::noinline]] inline bool test_threads(const Program& p, View text) {
  if (p.code.size() > limit) throw Error{0, "invalid small program"};
  size_t scratch[4 * limit];
  Capture hit;
  Runner<Program, limit, 1, 0, false> runner{p,       text, Mode::full,
                                             scratch, &hit, 0};
  runner.run(Candidate{});
  return runner.found;
}

template <bool Accelerate = false, class P>
constexpr void execute(const P& p, View text, Mode mode, size_t start,
                       size_t* scratch, Capture* out, Candidate candidate = {},
                       const LazySearch::Resume* resume = nullptr) {
  if (start > text.size()) return;
  if (!p.names.size() || p.names.size() > Names::compact ||
      p.code.size() > limit)
    throw Error{0, "invalid small program"};
  Runner<P> runner{p, text, mode, scratch, out, start};
  if (resume && resume->pos != View::npos) {
    // Only capture-free searches enter the lazy cache. Restore the
    // higher-priority threads and keep any lower-priority accepted span.
    if (p.names.size() != 1 || size_t(resume->count) > std::size(resume->pc) ||
        size_t(resume->count) > p.code.size() || resume->pos > text.size())
      throw Error{0, "invalid NFA resume"};
    runner.pos = resume->pos;
    runner.count = resume->count;
    for (int i = 0; i < resume->count; ++i) {
      runner.pending[0][i] = resume->pc[i];
      scratch[2 * i] = resume->offsets[i];
      scratch[2 * i + 1] = View::npos;
    }
    if (resume->begin != View::npos) {
      runner.found = true;
      out[0] = text.substr(resume->begin, resume->end - resume->begin);
    }
  }
  if constexpr (Accelerate) {
    if (!std::is_constant_evaluated() && mode == Mode::full &&
        text.size() >= 8 && p.names.size() > 1)
      return runner.template run<true>(candidate);
  }
  runner.run(candidate);
}

// Keep the large NFA state and register banks out of the fast stack frame.
template <size_t N>
[[gnu::noinline]] constexpr void simulate(const auto& p, View text, Mode mode,
                                          size_t start, Capture* out,
                                          Candidate candidate) {
  size_t scratch[N];
  // Prefer existing literal filters. Short searches seldom amortize the
  // subset cache. Constant evaluation continues to use the ordered runner.
  if (!std::is_constant_evaluated() && mode == Mode::search &&
      start < text.size() && text.size() - start >= 512 && !candidate.anchored &&
      candidate.byte < 0 && p.names.size() == 1) {
    LazySearch::Resume resume;
    LazySearch::ByteCycles cycles;
    if (!LazySearch::search(p, text, start, out, &cycles, &resume))
      execute<true>(p, text, mode, start, scratch, out, candidate, &resume);
    return;
  }
  execute<true>(p, text, mode, start, scratch, out, candidate);
}

constexpr size_t lookup(View pattern, const auto& names, View name) {
  for (size_t i = 1; i < names.size(); ++i) {
    auto n = names[i];
    if (n.length && pattern.substr(n.offset, n.length) == name) return i;
  }
  return names.size();
}

}  // namespace rexc::detail

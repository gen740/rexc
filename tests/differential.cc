#include <cstdlib>
#include <iostream>
#include <iterator>
#include <random>
#include <rexc/bytes.hh>
#include <string>
#include <string_view>
#include <vector>

// Compare raw pointer/length pairs with the independent ordered runner,
// including missing slots and zero-width captures at both ends of a buffer.
template <rexc::Literal P>
void check_buffer(std::string_view s, rexc::detail::Mode mode, size_t start,
                  const rexc::Capture* expected) {
  using rexc::detail::Mode;
  constexpr auto re = rexc::bytes::regex<P>;
  auto got = mode == Mode::search   ? re.search(s.data(), s.size(), start)
             : mode == Mode::prefix ? re.prefix(s.data(), s.size())
                                    : re.match(s.data(), s.size());
  for (size_t i = 0; i <= re.capture_count(); ++i) {
    if (got[i].pointer != expected[i].pointer ||
        got[i].length != expected[i].length) {
      std::cerr << "counted input mismatch " << P.view() << " at " << s.size()
                << " group " << i << '\n';
      std::abort();
    }
  }
  if (mode == Mode::full && re.test(s.data(), s.size()) != bool(got))
    std::abort();
  if (mode == Mode::search && !start &&
      re.contains(s.data(), s.size()) != bool(got))
    std::abort();
}

// Build the oracle without determinization or run skipping. Compare the
// address of every captured span, including unmatched and empty groups.
template <rexc::Literal P>
unsigned pressure(std::mt19937& rng) {
  using namespace rexc::detail;
  Compiler compiler{P.view()};
  compiler.parse();
  auto& p = compiler.p;
  auto re = rexc::bytes::compile(P.view());
  auto portable = rexc::bytes::compile(P.view(), rexc::no_jit);
  if (!re || !portable) std::abort();
  std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
  constexpr auto fixed = rexc::bytes::regex<P>;
  unsigned checks = 0;
  auto check_input = [&](const std::string& s, size_t start) {
    for (auto mode : {Mode::search, Mode::prefix, Mode::full}) {
      size_t pos = mode == Mode::search ? start : 0;
      Capture expected[Names::compact]{};
      execute(p, s, mode, pos, scratch.data(), expected);
      auto check = [&](const auto& engine) {
        auto got = mode == Mode::search   ? engine.search(s, pos)
                   : mode == Mode::prefix ? engine.prefix(s)
                                          : engine.match(s);
        if (mode == Mode::full && engine.test(s) != bool(expected[0])) {
          std::cerr << "Boolean mismatch " << P.view() << " at " << s.size()
                    << '\n';
          std::abort();
        }
        for (size_t i = 0; i < p.names.size(); ++i)
          if (got[i] != expected[i] ||
              (expected[i] && got[i]->data() != expected[i]->data())) {
            std::cerr << "Pressure mismatch " << P.view() << " at " << s.size()
                      << " group " << i << '\n';
            std::abort();
          }
        ++checks;
      };
      if (mode == Mode::search && !pos) {
        rexc::bytes::Captures caps;
        auto reused = re->search(s, caps);
        if (re->contains(s) != bool(expected[0])) std::abort();
        for (size_t i = 0; i < p.names.size(); ++i)
          if (reused[i] != expected[i] ||
              (expected[i] && reused[i]->data() != expected[i]->data()))
            std::abort();
      }
      check(*re);
      check(*portable);
      check(fixed);
      check_buffer<P>(s, mode, pos, expected);
      ++checks;
    }
  };
  for (int j = 0; j < 64; ++j) {
    std::string s(510 + rng() % 520, j % 3 ? 'a' : 'b');
    if (j % 4 == 0)
      for (auto& c : s) c = "ab"[rng() % 2];
    if (j % 4 == 1)
      for (int k = 0; k < 8; ++k) s[rng() % s.size()] = "ab!=\n"[rng() % 5];
    if (j % 4 == 2)
      for (size_t i = s.size() - 210; i < s.size(); ++i) s[i] = "ab"[rng() % 2];
    if (j >= 36) {
      // Short runs, partial periods, phase changes and block tails.
      constexpr size_t sizes[]{6,  7,  8,  9,  15,  16,  17,
                               31, 32, 33, 64, 256, 511, 512};
      auto n = sizes[(j - 36) % std::size(sizes)];
      s.assign(n, 'a');
      if (j >= 50) {
        for (size_t i = 1; i < n; i += 2) s[i] = 'b';
        if (n >= 64) s[n / 2] = s[n / 2 - 1];
        if (n >= 256) s.insert(5, 17, 'a');
      }
      if (j % 3 == 0) s += '!';
      if (j % 3 != 0) s += j >= 50 ? "ac" : "b";
    } else {
      s += "bz!ay="[j % 6];
    }
    check_input(s, rng() % 31);
  }
  // Check both sides of the verified prefix and the 32-byte block tails.
  // An interior mismatch must defeat the probe even if its samples agree.
  for (size_t length : {15, 16, 17, 18, 23, 24, 25, 31, 32, 33, 34, 47, 48, 49,
                        50, 95, 96, 97}) {
    std::string s(length, 'a');
    check_input(s, 0);
    s.back() = 'b';
    check_input(s, 0);
    s[7] = '!';
    check_input(s, 0);
    if (length > 17) {
      s[7] = 'a';
      s[16] = '!';
      check_input(s, 0);
    }
  }
  return checks;
}

// Enumerate short inputs including empty matches and near misses. Check
// every start, including EOF, so the tagged prefix/search verifier also
// has to preserve the original (untrimmed) capture addresses.
template <rexc::Literal P>
unsigned spans() {
  using namespace rexc::detail;
  Compiler c{P.view()};
  c.parse();
  const auto& p = c.p;
  auto native = rexc::bytes::compile(P.view());
  auto portable = rexc::bytes::compile(P.view(), rexc::no_jit);
  if (!native || !portable) std::abort();
  std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
  unsigned checks = 0;
  for (int i = 0; i < 364; ++i) {
    std::string s;
    for (int v = i; v; v = (v - 1) / 3) s += "ab!"[(v - 1) % 3];
    for (auto mode : {Mode::full, Mode::prefix, Mode::search}) {
      size_t last = mode == Mode::search ? s.size() : 0;
      for (size_t start = 0; start <= last; ++start) {
        Capture expected[Names::compact]{};
        execute(p, s, mode, start, scratch.data(), expected);
        auto check = [&](const auto& engine) {
          auto m = mode == Mode::full     ? engine.match(s)
                   : mode == Mode::prefix ? engine.prefix(s)
                                          : engine.search(s, start);
          for (size_t g = 0; g < p.names.size(); ++g) {
            auto v = m[g];
            if (v != expected[g] || (v && v->data() != expected[g]->data())) {
              std::cerr << "Span mismatch " << P.view() << " input '" << s
                        << "' mode " << int(mode) << " start " << start
                        << " group " << g << '\n';
              std::abort();
            }
          }
          ++checks;
        };
        check_buffer<P>(s, mode, start, expected);
        ++checks;
        check(rexc::bytes::regex<P>);
        check(*native);
        check(*portable);
      }
    }
  }
  return checks;
}

// Use the unfiltered Thompson runner as an oracle for the optimized public
// operations. Compare addresses as well as contents to catch shifted spans.
// Mix compatible and incompatible branches to exercise both plan acceptance
// and fallback. Keep a separate seed so new cases do not alter the other suites.
unsigned mixed_choices() {
  using namespace rexc::detail;
  std::mt19937 rng(76231);
  constexpr View arms[] = {"ab",           "ab(?:a|ab)",
                           "ab.?a",        "ab(?:b?|c)",
                           "abx{0,33}xy",  "abx{0,2}x{0,4}yx",
                           "abx{0,2}?xy",  "ab.{0,40}cd",
                           "ab.{0,10}bc",  "ab(?:bc|b)",
                           "ab(?:b|bcd)",  "ab(ba)+",
                           "ab[ab]*",      "ab.+",
                           "ab.*",         "ab[bc]+",
                           "ab[bc]+a",     "abx*?",
                           "xy?",          "b*",
                           "(ab)|(abc)",   "(ab.*)",
                           "[ac]b(c+)",    "(?:cd)",
                           "(?:[0-9]|bc)", "(ab)([bc]*)",
                           "ab[b]{1,3}c",  "ab[a-z]{0,20}b",
                           "ab.{0,1}c?d",  "a",
                           "a?",           "x",
                           "xy",           "ba",
                           "cd",           "abc",
                           "abcdef"};
  unsigned checks = 0;
  for (int trial = 0; trial < 1200; ++trial) {
    std::string pattern;
    for (int k = 2 + rng() % 7; k > 0; --k) {
      if (!pattern.empty()) pattern += '|';
      pattern += arms[rng() % std::size(arms)];
    }
    Compiler ref{pattern, true};
    ref.parse();
    auto re = rexc::bytes::compile(pattern);
    if (!re) std::abort();
    std::vector<size_t> scratch;
    for (int j = 0; j < 16; ++j) {
      std::string s(j % 3 ? "ab" : "");
      for (int z = rng() % 60; z > 0; --z) s += "abcdbx!\n"[rng() % 8];
      for (auto mode : {Mode::full, Mode::prefix, Mode::search}) {
        Capture expected[Names::compact];
        size_t pos = mode == Mode::search ? rng() % (s.size() + 1) : 0;
        LargePlan::threads(ref.p, s, mode, pos, expected, scratch,
                           LargePlan::Bytes{ref.p});
        auto got = mode == Mode::full     ? re->match(s)
                   : mode == Mode::prefix ? re->prefix(s)
                                          : re->search(s, pos);
        for (size_t i = 0; i < ref.p.names.size(); ++i) {
          if (got[i] != expected[i] ||
              (expected[i] && got[i]->data() != expected[i]->data())) {
            std::cerr << "Mixed choice mismatch " << pattern << " at " << pos
                      << " group " << i << '\n';
            std::abort();
          }
        }
        if (mode == Mode::full && re->test(s) != bool(expected[0])) std::abort();
        ++checks;
      }
    }
  }
  return checks;
}

// Compare every transition, including rejecting rows and jumps across
// word boundaries, against the independent per-column construction.
static void compare_tables() {
  using namespace rexc::detail;
  for (int n : {1, 28, 29, 30, 31, 32, 33, 60, 90, 116}) {
    auto repeat = "[0-9]{0," + std::to_string(n) + "}";
    for (auto pattern : {"a" + repeat + "bc", "(ab|c)+" + repeat + "$",
                         "^" + repeat + "(xyz|[a-z])*", repeat + "a?"}) {
      Compiler compiler{pattern, true};
      compiler.parse();
      auto reference = compiler;
      reference.dynamic = false;
      auto a = compiler.finish();
      auto b = reference.finish();
      if (a.rows.empty() || a.rows.size() != b.rows.size() ||
          a.classes != b.classes || a.edges != b.edges)
        std::abort();
      for (size_t i = 0; i < a.rows.size(); ++i)
        if (a.rows[i].accept != b.rows[i].accept) std::abort();
    }
  }
}

int main() {
  compare_tables();
  std::cout << mixed_choices() << " mixed choice checks passed\n";
  using namespace rexc::detail;
  std::mt19937 rng(242);
  std::string atoms[]{"a", "b",   "[ab]", "[bc]",    "[^a]",
                      "c", "(a)", "(b+)", "(?:a|b)", "(c){0}"};
  std::string quant[]{"", "?", "+", "*", "{1,2}", "{0,2}"};
  unsigned n = 0;
  for (int k = 0; k < 1500; k++) {
    std::string pat;
    for (int j = rng() % 5 + 1; j > 0; --j) {
      auto atom = atoms[rng() % 10];
      pat += atom;
      if (atom != "(c){0}") pat += quant[rng() % 6];
    }
    auto native = rexc::bytes::compile(pat);
    auto re = rexc::bytes::compile(pat, rexc::no_jit);
    if (!re || !native) {
      std::cerr << "Failed to compile generated pattern " << pat << '\n';
      return 1;
    }
    auto p = Compiler{pat}.build();
    LargePlan wide(p);
    rexc::base::Vec<size_t> workspace;
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (int i = 0; i < 50; i++) {
      std::string s;
      for (int j = rng() % 30; j > 0; --j) s += "abcc "[rng() % 5];
      // A Boolean probe can stop before a greedy or higher-priority thread
      // finishes. Compare existence and all range spans with the tagged VM.
      size_t expected = 0, pos = 0;
      auto range = native->find_all(s);
      auto it = range.begin();
      while (pos <= s.size()) {
        Capture ref[Names::compact]{};
        execute(p, s, Mode::search, pos, scratch.data(), ref);
        if (!ref[0]) break;
        if (it == range.end()) std::abort();
        for (size_t g = 0; g < p.names.size(); ++g) {
          auto v = (*it)[g];
          if (v != ref[g] || (v && v->data() != ref[g]->data())) std::abort();
        }
        pos = next_offset(s, *ref[0]);
        ++expected;
        ++it;
      }
      if (it != range.end() || range.count() != expected ||
          re->find_all(s).count() != expected ||
          native->contains(s) != bool(expected) ||
          re->contains(s) != bool(expected)) {
        std::cerr << "Range mismatch " << pat << " on '" << s << "'\n";
        return 1;
      }
      for (auto mode : {Mode::search, Mode::prefix, Mode::full}) {
        size_t start = mode == Mode::search ? rng() % (s.size() + 1) : 0;
        Capture out[Names::compact]{};
        execute(p, s, mode, start, scratch.data(), out);
        auto got = mode == Mode::full     ? re->match(s)
                   : mode == Mode::prefix ? re->prefix(s)
                                          : re->search(s, start);
        auto jit = mode == Mode::full     ? native->match(s)
                   : mode == Mode::prefix ? native->prefix(s)
                                          : native->search(s, start);
        Capture large[Names::compact]{};
        wide.run(p, s, mode, start, large, workspace);
        n += 3;
        for (size_t g = 0; g < p.names.size(); g++)
          if (large[g] != out[g] || got[g] != out[g] || jit[g] != out[g] ||
              (out[g] && (out[g]->data() != large[g]->data() ||
                          out[g]->data() != got[g]->data() ||
                          out[g]->data() != jit[g]->data()))) {
            std::cerr << pat << " input '" << s << "' start " << start
                      << " mode " << int(mode) << " group " << g << '\n';
            return 1;
          }
      }
    }
  }
  // Reuse each native cache across different class sequences, starting
  // offsets and partial cycles. Include fresh starts and older survivors.
  for (auto pattern :
       {"(?:[a-z]+!|[0-9]+#)", "(?:[ab]+c|a+b*d)", "(?:[ab]c)+!",
        "(?:[a-z]bc|[0-9]x)+!", "(?:[ab]cde|[cd]b)+!", "[ab]*a[ab]{6}!"}) {
    auto p = Compiler{pattern}.build();
    auto native = rexc::bytes::compile(pattern);
    if (!native) return 1;
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (std::string unit : {"a", "ab", "ac", "abc", "acde", "cb", "3x", "12"}) {
      std::string text(23, '?');
      while (text.size() < 1200) text += unit;
      for (int j = 0; j < 12; ++j) {
        auto s = text.substr(0, text.size() - j) + (j % 3 == 0   ? "!"
                                                    : j % 3 == 1 ? "!!abc!"
                                                                 : "#");
        size_t start = rng() % 47;
        Capture out;
        execute(p, s, Mode::search, start, scratch.data(), &out);
        auto got = native->search(s, start)[0];
        if (got != out || (out && got->data() != out->data())) {
          std::cerr << "Cycle mismatch in " << pattern << " with unit " << unit
                    << '\n';
          return 1;
        }
        ++n;
      }
    }
  }
#define CASE(family, id, pattern, groups) n += pressure<pattern>(rng);
#include "../bench/pressure/cases.inc"
#undef CASE
  n += pressure<R"(((a|b)+)\b!)">(rng);
  n += pressure<"((a|b)+?)(ab)*ac">(rng);
  n += pressure<"[ab]*a[ab]{6}(?:z|y)|[ab]*">(rng);
  n += pressure<"a*[ab]{64}">(rng);
  n += pressure<"[ab]*a[ab]{6}[^ab]">(rng);
  n += pressure<"[ab]*a[ab]{6}(?:a|z)">(rng);
  n += pressure<"[ab]*a[ab]{6}(?:xy|z)">(rng);
  n += pressure<"[ab]*[abc]{6}z">(rng);
  n += pressure<"(?:aa)*b">(rng);
  n += pressure<"(a*)(b*?)!(a*)">(rng);
  n += pressure<"((?:a|b)*)a?b">(rng);
  n += pressure<"(a+)(a+)(a+)(a+)(a+)(a+)(a+)(a+)(a+)b">(rng);
  n += pressure<R"(^a{4,}\bb?$)">(rng);
  n += pressure<"(?:a{7,}|b+)c">(rng);
  n += pressure<"^(a{1,4})+b$">(rng);
  // Equal lead counts with different byte lengths and overlapping starts.
  n += pressure<R"(a((?:[ab]|\xc2[\x80-\xbf]){18})([ab]))">(rng);
  n += pressure<R"(a((?:[ab]|\xc2[\x80-\xbf]){18})b)">(rng);
  n += pressure<"a([ab]{0,40})([ab]{0,44})b">(rng);
  // Fixed-width paths must keep the last repeated capture, a missing
  // zero-count group and a participating empty group at the end distinct.
  n += spans<"([ab]){2}()$">();
  n += spans<"^(a){0}()$">();
  n += spans<"(a*?)+b">();
  n += spans<"([ab]*?)+!">();
  n += spans<"^(a+?)(a+)$">();
  n += spans<"((a+?)(a+))+b">();
  n += spans<"(a+)|(b+)">();
  n += spans<"(a|aa)*">();
  n += spans<"(a|)*b">();
  n += spans<R"(([ab]??)+!)">();
  n += spans<"(a*?)(b+?)!">();
  n += spans<R"((a??)b)">();
  n += spans<"(a*?)">();
  n += spans<"(a*?)a">();
  n += spans<"(.*)!(.*)">();
  n += spans<"(a|b)*(a)?">();
  n += spans<"(?:a|b)([ab]+)([ab]+)!">();
  n += spans<"((?:ab|a)+?)+!">();
  std::cout << n << " differential checks passed\n";
}

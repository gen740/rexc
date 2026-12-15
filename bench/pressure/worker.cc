#ifndef REXC_ONLY
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <re2/re2.h>
#include <rure.h>

#include <ctre.hpp>
#include <regex>
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <rexc/bytes.hh>
#include <string>

namespace {

using View = std::string_view;
using Clock = std::chrono::steady_clock;
using namespace std::literals;

std::string input(View id, size_t n, bool hit) {
  std::string s(n + 2, 'a');
  if (id.starts_with("equals")) {
    if (hit) s[n / 2] = '=';
  } else if (id.starts_with("history") || id.starts_with("cache") ||
             id == "dot15") {
    // A fixed xorshift32 stream makes successive suffix windows vary.
    std::uint32_t seed = 0x12345678;
    for (char& c : s) {
      seed ^= seed << 13;
      seed ^= seed >> 17;
      seed ^= seed << 5;
      c = (seed & 1) ? 'a' : 'b';
    }
    if ((id == "cache_late" || id == "cache_overflow") && n > 256)
      std::fill_n(s.begin(), n - 256, 'b');
    size_t lag = id.starts_with("cache") ? 7 : id == "history12" ? 12 : 16;
    s.back() = id.starts_with("cache") ? 'z' : 'b';
    s[s.size() - 1 - lag] = hit ? 'a' : 'b';
  } else {
    if (id == "choice_periodic")
      for (size_t i = 1; i < n; i += 2) s[i] = 'b';
    s.back() = id.starts_with("choice") ? 'c' : 'b';
    if (!hit) s[n] = '!';
  }
  return s;
}

// Consume both boundaries of every requested group. Unmatched and empty
// groups have distinct signatures. Group conventions can vary by engine.
struct Answer {
  bool matched;
  std::uint64_t digest = 0;

  void tag(size_t first, size_t last) {
    digest = digest * 1000003 + first * 131071 + last + 1;
  }

  void group(View s, View v) {
    if (!v.data())
      tag(0, 0);
    else
      tag(v.data() - s.data() + 1, v.size());
  }

  bool operator==(const Answer&) const = default;
};

template <int K>
Answer result(View s, const auto& m) {
  Answer a{bool(m)};
  if (a.matched)
    for (int i = 1; i <= K; ++i) a.group(s, m[i].value_or(View{}));
  return a;
}

template <int K, bool Search>
Answer run_rexc(const auto& re, View s) {
  if constexpr (Search) return {bool(re.search(s))};
  if constexpr (!K) return {re.test(s)};
  return result<K>(s, re.match(s));
}

template <bool Search, int K>
Answer reference(View pattern, View s) {
  using namespace rexc::detail;
  Compiler c{pattern};
  c.parse();
  const auto& p = c.p;
  if (p.names.size() != K + 1) std::abort();
  std::vector<size_t> scratch(4 * p.names.size() * p.code.size());
  Capture out[4]{};
  execute(p, s, Search ? Mode::search : Mode::full, 0, scratch.data(), out);
  Answer a{bool(out[0])};
  if (a.matched)
    for (int i = 1; i <= K; ++i) a.group(s, out[i].value_or(View{}));
  return a;
}

struct Limit {};

template <class F>
void measure(View s, bool expected, F fn) {
#ifdef TRACE_PRESSURE
  auto a = fn(s);
  if (a.matched != expected) std::abort();
  using namespace rexc::detail;
  std::cout << visits << ',' << copies << ',' << copied << ',' << steps << ','
            << built << ',' << fallback << ',' << fallback_at << ',' << resume_at
            << '\n';
#else
  auto answer = fn(s);
  if (answer.matched != expected) {
    std::cout << "mismatch\n";
    return;
  }
  size_t loops = 1;
  auto batch = [&] {
    auto start = Clock::now();
    for (size_t i = 0; i < loops; ++i) {
      asm volatile("" ::: "memory");
      if (fn(s) != answer) std::abort();
    }
    return std::chrono::duration<double, std::nano>(Clock::now() - start)
        .count();
  };
  while (batch() < 500000) loops *= 2;
  std::array<double, 5> samples;
  for (auto& sample : samples) sample = batch() / loops;
  std::sort(samples.begin(), samples.end());
  std::cout << "ok," << answer.digest << ',' << samples[2] << '\n';
#endif
}

template <rexc::Literal P, int K, bool Search>
int run(View engine, View s, bool hit) {
  constexpr auto pattern = P.view();
  if (engine == "oracle") {
    auto a = reference<Search, K>(pattern, s);
    if (a.matched != hit) return 3;
    std::cout << a.digest << '\n';
  } else if (engine == "rexc dynamic") {
    auto re = rexc::bytes::compile(pattern);
    if (!re) return 4;
    measure(s, hit, [&](View v) { return run_rexc<K, Search>(*re, v); });
  } else if (engine == "rexc static") {
    measure(s, hit,
            [](View v) { return run_rexc<K, Search>(rexc::bytes::regex<P>, v); });
  }
#ifndef REXC_ONLY
  else if (engine == "CTRE") {
    static constexpr auto ct = ctll::fixed_string{P.data};
    measure(s, hit, [](View v) {
      if constexpr (Search) return Answer{bool(ctre::search<ct>(v))};
      auto m = ctre::match<ct>(v);
      Answer a{bool(m)};
      if constexpr (K > 0)
        if (m) {
          auto group = [&](auto g) { a.group(v, g ? g.to_view() : View{}); };
          group(m.template get<1>());
          if constexpr (K == 3) {
            group(m.template get<2>());
            group(m.template get<3>());
          }
        }
      return a;
    });
  } else if (engine == "RE2") {
    RE2::Options opts;
    opts.set_encoding(RE2::Options::EncodingLatin1);
    RE2 re(pattern, opts);
    if (!re.ok()) return 5;
    View groups[4];
    measure(s, hit, [&](View v) {
      Answer a{re.Match(v, 0, v.size(),
                        Search ? RE2::UNANCHORED : RE2::ANCHOR_BOTH,
                        K ? groups : nullptr, K ? K + 1 : 0)};
      if (a.matched)
        for (int i = 1; i <= K; ++i) a.group(v, groups[i]);
      return a;
    });
  } else if (engine == "std::regex") {
    std::regex re(std::string(pattern),
                  std::regex::ECMAScript | std::regex::optimize);
    std::cmatch m;
    measure(s, hit, [&](View v) {
      bool ok = Search ? std::regex_search(v.begin(), v.end(), m, re)
                       : std::regex_match(v.begin(), v.end(), m, re);
      Answer a{ok};
      if (ok)
        for (int i = 1; i <= K; ++i)
          a.group(v, m[i].matched ? View(m[i].first, m[i].length()) : View{});
      return a;
    });
  } else {
    auto source =
        Search ? std::string(pattern) : "\\A(?:" + std::string(pattern) + ")\\z";
    if (engine == "PCRE2-JIT") {
      int error;
      size_t offset;
      auto re = pcre2_compile((PCRE2_SPTR)source.data(), source.size(), 0,
                              &error, &offset, nullptr);
      if (!re || pcre2_jit_compile(re, PCRE2_JIT_COMPLETE)) return 6;
      auto md = pcre2_match_data_create_from_pattern(re, nullptr);
      measure(s, hit, [&](View v) {
        int rc = pcre2_jit_match(re, (PCRE2_SPTR)v.data(), v.size(), 0, 0, md,
                                 nullptr);
        if (rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_JIT_STACKLIMIT ||
            rc == PCRE2_ERROR_DEPTHLIMIT)
          throw Limit{};
        if (rc < 0 && rc != PCRE2_ERROR_NOMATCH) std::exit(7);
        Answer a{rc > 0};
        if (a.matched && K) {
          auto o = pcre2_get_ovector_pointer(md);
          for (int i = 1; i <= K; ++i)
            a.group(v, o[2 * i] == PCRE2_UNSET
                           ? View{}
                           : v.substr(o[2 * i], o[2 * i + 1] - o[2 * i]));
        }
        return a;
      });
      pcre2_match_data_free(md);
      pcre2_code_free(re);
    } else if (engine == "Rust regex") {
      auto re = rure_compile((const uint8_t*)source.data(), source.size(), 0,
                             nullptr, nullptr);
      if (!re) return 8;
      auto caps = rure_captures_new(re);
      measure(s, hit, [&](View v) {
        auto data = (const uint8_t*)v.data();
        if constexpr (!K) return Answer{rure_is_match(re, data, v.size(), 0)};
        Answer a{rure_find_captures(re, data, v.size(), 0, caps)};
        if (a.matched)
          for (int i = 1; i <= K; ++i) {
            rure_match m;
            a.group(v, rure_captures_at(caps, i, &m)
                           ? v.substr(m.start, m.end - m.start)
                           : View{});
          }
        return a;
      });
      rure_captures_free(caps);
      rure_free(re);
    } else
      return 9;
  }
#else
  else
    return 10;
#endif
  return 0;
}

}  // namespace

int main(int argc, char** argv) try {
  if (argc != 2 && argc != 5) return 1;
  View engine = argv[1];
  if (argc == 2) {
#define CASE(f, id, p, k) \
  std::cout << #f << ',' << #id << ',' << p << ',' << k << '\n';
#include "cases.inc"
#undef CASE
    return 0;
  }
  auto n = std::stoul(argv[3]);
  if (n < 16 || n > 65536) return 1;
  bool hit = View(argv[4]) == "hit";
#define CASE(f, id, p, k)                               \
  if (View(argv[2]) == #id)                             \
    return run<p, k, (View(#id).starts_with("cache"))>( \
        engine, input(#id, n, hit), hit);
#include "cases.inc"
#undef CASE
  return 2;
} catch (Limit) {
  std::cout << "limit\n";
}
#ifndef REXC_ONLY
catch (const std::regex_error& e) {
  if (e.code() != std::regex_constants::error_complexity &&
      e.code() != std::regex_constants::error_stack)
    return 11;
  std::cout << "limit\n";
}
#endif

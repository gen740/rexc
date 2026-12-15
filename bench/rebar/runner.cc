#include <charconv>
#include <chrono>
#include <iostream>
#include <map>
#include <rexc/rexc.hh>
#include <stdexcept>
#ifdef MEMORY
#include <sys/resource.h>

#include <fstream>
#endif
#ifdef COMPARE
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <re2/re2.h>
#include <rure.h>

#include <ctre.hpp>
#endif

namespace {

using namespace std;
using Clock = chrono::steady_clock;
using Ns = chrono::nanoseconds;
using View = string_view;
map<string, string> config;

void check(bool ok, const char* error) {
  if (!ok) throw runtime_error(error);
}

void read_klv() {
  string k, n;
  while (getline(cin, k, ':')) {
    check(bool(getline(cin, n, ':')), "missing length");
    size_t len = 0;
    auto [p, ec] = from_chars(n.data(), n.data() + n.size(), len);
    check(ec == errc{} && p == n.data() + n.size() && len <= 1024 * 1024 * 1024,
          "invalid length");
    auto [it, added] = config.try_emplace(k, len, '\0');
    check(added, "expected a single pattern and unique keys");
    check(cin.read(it->second.data(), len) && cin.get() == '\n', "invalid KLV");
  }
  check(config.at("unicode") == "false", "byte mode only");
}

template <class F>
size_t workload(View model, View text, F scan) {
  if (model != "grep") return scan(text);
  size_t count = 0;
  while (!text.empty()) {
    auto pos = text.find('\n');
    auto line = text.substr(0, pos);
    if (pos != View::npos && line.ends_with('\r')) line.remove_suffix(1);
    count += scan(line);
    if (pos == View::npos) break;
    text.remove_prefix(pos + 1);
  }
  return count;
}

template <class R>
size_t run_rexc(const R& re, View model, View text) {
  return workload(model, text, [&](View s) -> size_t {
    if (model == "grep") return bool(re.search(s));
    size_t total = 0;
    auto add = [&](View hit) { total += model == "count" ? 1 : hit.size(); };
    if constexpr (requires { re.for_each_span(s, add); })
      re.for_each_span(s, add);
    else
      for (const auto& m : re.find_all(s)) add(m.view());
    return total;
  });
}

template <class F>
void measure(F fn, bool quiet) {
#ifdef COMPARE
  // One fresh process per engine and round. Validate before timing.
  auto expected = stoull(config.at("expected"));
  check(fn() == expected, "incorrect result");
#ifdef MEMORY
#if defined(__APPLE__)
  rusage info{};
  check(!getrusage(RUSAGE_SELF, &info), "getrusage");
  cout << info.ru_maxrss << '\n';
#elif defined(__linux__)
  // getrusage may include the Python parent's pre-exec high water mark.
  ifstream status("/proc/self/status");
  string key;
  while (status >> key && key != "VmHWM:") {
    string rest;
    getline(status, rest);
  }
  size_t kib;
  check(bool(status >> kib), "VmHWM unavailable");
  cout << kib * 1024 << '\n';
#else
#error Unsupported RSS unit
#endif
  return;
#endif
  size_t loops = 1;
  for (;;) {
    size_t sum = 0;
    auto t = Clock::now();
    for (size_t i = 0; i < loops; ++i) {
      auto value = fn();
      asm volatile("" : : "r"(value) : "memory");
      sum += value;
    }
    auto elapsed = chrono::duration_cast<Ns>(Clock::now() - t).count();
    check(sum == expected * loops, "incorrect timed result");
    if (elapsed >= 5000000) {
      cout << elapsed << ',' << loops << '\n';
      return;
    }
    loops *= 2;
  }
#else
  vector<pair<long long, size_t> > samples;
  for (bool warm : {true, false}) {
    string prefix = warm ? "max-warmup-" : "max-";
    auto iters = stoull(config.at(prefix + "iters"));
    auto budget = Ns(stoll(config.at(prefix + "time")));
    auto start = Clock::now();
    for (size_t i = 0; i < iters; ++i) {
      auto t = Clock::now();
      auto count = fn();
      asm volatile("" : : "r"(count) : "memory");
      auto end = Clock::now();
      if (!warm)
        samples.emplace_back(chrono::duration_cast<Ns>(end - t).count(), count);
      if (end - start >= budget) break;
    }
  }
  if (!quiet)
    for (auto [time, value] : samples) cout << time << ',' << value << '\n';
#endif
}

#ifdef COMPARE
// All comparison cases have non-empty matches. Preserve the original subject
// and offset at every step so anchors retain their meaning.
template <class F>
size_t iterate(View model, View text, F find) {
  return workload(model, text, [&](View s) -> size_t {
    size_t total = 0;
    for (size_t pos = 0; pos <= s.size();) {
      auto [a, b] = find(s, pos);
      if (a == View::npos) break;
      if (model == "grep") return 1;
      check(b > a && a >= pos, "unexpected empty or overlapping match");
      total += model == "count" ? 1 : b - a;
      pos = b;
    }
    return total;
  });
}

using Span = pair<size_t, size_t>;
constexpr Span miss{View::npos, 0};

template <rexc::Literal P>
void fixed(bool ctre_mode, View model, View text, bool quiet) {
  if (!ctre_mode) {
    measure([&] { return run_rexc(rexc::regex<P>, model, text); }, quiet);
    return;
  }
  static constexpr auto pat = ctll::fixed_string{P.data};
  measure(
      [&] {
        size_t total = 0;
        for (auto m : ctre::search_all<pat>(text))
          total += model == "count" ? 1 : m.to_view().size();
        return total;
      },
      quiet);
}

void compare(View engine, string pat, View model, View text, bool quiet) {
  if (engine == "static" || engine == "ctre") {
#define ENTRY(name, pattern)                       \
  if (config.at("name") == name && pat == pattern) \
    return fixed<pattern>(engine == "ctre", model, text, quiet);
#include "static.inc"
#undef ENTRY
    throw runtime_error("no static specialization");
  }
  if (engine == "re2") {
    RE2::Options opts;
    opts.set_encoding(RE2::Options::EncodingLatin1);
    RE2 re(pat, opts);
    check(re.ok(), "RE2 compile");
    measure(
        [&] {
          return iterate(model, text, [&](View s, size_t pos) -> Span {
            View v;
            if (!re.Match(s, pos, s.size(), RE2::UNANCHORED, &v, 1)) return miss;
            size_t a = v.data() - s.data();
            return {a, a + v.size()};
          });
        },
        quiet);
  } else if (engine == "pcre2") {
    int err;
    size_t offset;
    auto re = pcre2_compile((PCRE2_SPTR)pat.data(), pat.size(), 0, &err, &offset,
                            nullptr);
    check(re && !pcre2_jit_compile(re, PCRE2_JIT_COMPLETE), "PCRE2 JIT");
    auto data = pcre2_match_data_create_from_pattern(re, nullptr);
    check(data, "PCRE2 data");
    measure(
        [&] {
          return iterate(model, text, [&](View s, size_t pos) -> Span {
            auto rc = pcre2_jit_match(re, (PCRE2_SPTR)s.data(), s.size(), pos, 0,
                                      data, nullptr);
            if (rc == PCRE2_ERROR_NOMATCH) return miss;
            check(rc > 0, "PCRE2 resource limit");
            auto v = pcre2_get_ovector_pointer(data);
            return {v[0], v[1]};
          });
        },
        quiet);
    pcre2_match_data_free(data);
    pcre2_code_free(re);
  } else if (engine == "rust") {
    auto re = rure_compile((const uint8_t*)pat.data(), pat.size(), 0, nullptr,
                           nullptr);
    check(re, "Rust compile");
    measure(
        [&] {
          return iterate(model, text, [&](View s, size_t pos) -> Span {
            rure_match m;
            if (!rure_find(re, (const uint8_t*)s.data(), s.size(), pos, &m))
              return miss;
            return {m.start, m.end};
          });
        },
        quiet);
    rure_free(re);
  } else
    throw runtime_error("unknown engine");
}
#endif

}  // namespace

int main(int argc, char** argv) try {
  bool quiet = false;
  View engine = "rexc";
  for (int i = 1; i < argc; ++i) {
    View arg = argv[i];
    if (arg == "--version") {
      cout << "rexc-klv-1\n";
      return 0;
    }
    if (arg == "--quiet" || arg == "-q")
      quiet = true;
    else
      engine = arg;
  }
  read_klv();
#ifdef COMPARE
  check(argc == 3, "engine and expected count required");
  engine = argv[1];
  config["expected"] = argv[2];
#endif
  View model = config.at("model"), text = config.at("haystack");
  check(model == "count" || model == "count-spans" || model == "grep",
        "unsupported model");
  string pat = config.at("pattern");
  if (config.at("case-insensitive") == "true") pat = "(?i)" + pat;
#ifdef COMPARE
  if (engine != "rexc") {
    compare(engine, pat, model, text, quiet);
    return 0;
  }
#endif
  check(engine == "rexc", "unknown engine");
  auto re = rexc::compile(pat);
  if (!re) throw runtime_error(string(re.error().detail));
  measure([&] { return run_rexc(*re, model, text); }, quiet);
} catch (const exception& e) {
  cerr << e.what() << '\n';
  return 1;
}

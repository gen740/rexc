// One process per engine/workload. Input preparation is outside the timer.
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <re2/re2.h>
#include <rure.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <rexc/dynamic.hh>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lines.hh"

#ifdef REXC_BENCH_HEAP
#include <malloc/malloc.h>

#include <rexc/diagnostics.hh>
#include <type_traits>
#endif

namespace {

using namespace std;
using View = string_view;
using Clock = chrono::steady_clock;
using Ns = chrono::nanoseconds;

struct Rejected : runtime_error {
  using runtime_error::runtime_error;
};

struct Limit : runtime_error {
  using runtime_error::runtime_error;
};

struct Mismatch : runtime_error {
  using runtime_error::runtime_error;
};

void verify(size_t result, size_t expected) {
  if (result != expected)
    throw Mismatch("expected " + to_string(expected) + ", got " +
                   to_string(result));
}

struct Options {
  bool unicode, fold;
};

// In blocked mode stdin is a turnstile. Each engine keeps its compiled
// expression and scratch space while the other processes take their turns.
// All pipe traffic, including the readiness handshake, is outside the timer.
bool blocked = false;

void wait_for_turn(int round, size_t loops = 1) {
  if (!blocked || round < 0) return;
  if (round == 0) cout << "ready " << loops << '\n';
  cout.flush();
  if (cin.get() != '+') throw runtime_error("missing sample request");
}

template <bool Unicode>
struct Rex {
  static auto build(View p) {
    if constexpr (Unicode)
      return rexc::compile(p);
    else
      return rexc::bytes::compile(p);
  }

  using Result = decltype(build(View{}));
  Result re;

  Rex(View p, Options o) : re(o.fold ? build("(?i)" + string(p)) : build(p)) {
    if (!re)
      throw Rejected(string(re.error().detail) + " at " +
                     to_string(re.error().offset));
  }

  void prepare(bool) {}

  size_t count(View s) { return re->find_all(s).count(); }

  bool contains(View s) { return re->contains(s); }

  template <bool Caps, class F>
  void each(View s, F emit) {
    for (const auto& m : re->find_all(s)) {
      size_t groups = 1;
      if constexpr (Caps)
        for (size_t i = 1; i <= re->capture_count(); ++i)
          groups += m[i].has_value();
      emit(m.view(), groups);
    }
  }
};

struct Span {
  size_t a, b, groups;
};

constexpr Span miss{View::npos, 0, 0};

template <class T>
struct Iterator {
  bool unicode;

  template <bool Caps, class F>
  void each(View s, F emit) {
    size_t previous = View::npos;
    for (size_t pos = 0; pos <= s.size();) {
      auto [a, b, groups] = static_cast<T*>(this)->template find<Caps>(s, pos);
      if (a == View::npos) break;
      if (a < pos || b < a || b > s.size()) throw runtime_error("invalid span");
      if (a != b || b != previous) emit(s.substr(a, b - a), groups);
      previous = b;
      pos = b;
      if (a == b) {
        ++pos;
        if (unicode)
          while (pos < s.size() && (s[pos] & 0xc0) == 0x80) ++pos;
      }
    }
  }
};

struct Google : Iterator<Google> {
  static RE2::Options options(Options o) {
    RE2::Options opts;
    opts.set_log_errors(false);
    if (!o.unicode) opts.set_encoding(RE2::Options::EncodingLatin1);
    opts.set_case_sensitive(!o.fold);
    return opts;
  }

  RE2 re;
  vector<View> groups;

  Google(View p, Options o) : Iterator{o.unicode}, re(p, options(o)) {
    if (!re.ok()) throw Rejected(re.error());
  }

  void prepare(bool caps) {
    if (caps) groups.resize(1 + re.NumberOfCapturingGroups());
  }

  bool contains(View s) {
    return re.Match(s, 0, s.size(), RE2::UNANCHORED, nullptr, 0);
  }

  template <bool Caps>
  Span find(View s, size_t pos) {
    View v;
    auto out = Caps ? groups.data() : &v;
    if (!re.Match(s, pos, s.size(), RE2::UNANCHORED, out,
                  Caps ? groups.size() : 1))
      return miss;
    size_t n = 0;
    if constexpr (Caps)
      for (auto g : groups) n += g.data() != nullptr;
    size_t a = out[0].data() - s.data();
    return {a, a + out[0].size(), n};
  }
};

struct Perl : Iterator<Perl> {
  unique_ptr<pcre2_code, decltype(&pcre2_code_free)> re{nullptr,
                                                        pcre2_code_free};
  unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data{
      nullptr, pcre2_match_data_free};

  Perl(View p, Options o) : Iterator{o.unicode} {
    int err;
    size_t offset;
    uint32_t flags = (o.unicode ? PCRE2_UCP | PCRE2_MATCH_INVALID_UTF : 0) |
                     (o.fold ? PCRE2_CASELESS : 0);
    re.reset(pcre2_compile((PCRE2_SPTR)p.data(), p.size(), flags, &err, &offset,
                           nullptr));
    if (!re)
      throw Rejected("PCRE2 " + to_string(err) + " at " + to_string(offset));
    if (int rc = pcre2_jit_compile(re.get(), PCRE2_JIT_COMPLETE))
      throw Rejected("JIT " + to_string(rc));
  }

  void prepare(bool caps) {
    data.reset(caps ? pcre2_match_data_create_from_pattern(re.get(), nullptr)
                    : pcre2_match_data_create(1, nullptr));
    if (!data) throw bad_alloc();
  }

  bool contains(View s) { return find<false>(s, 0).a != View::npos; }

  template <bool Caps>
  Span find(View s, size_t pos) {
    int rc = pcre2_jit_match(re.get(), (PCRE2_SPTR)s.data(), s.size(), pos, 0,
                             data.get(), nullptr);
    if (rc == PCRE2_ERROR_NOMATCH) return miss;
    if (rc < 0) throw Limit("PCRE2 match error " + to_string(rc));
    auto v = pcre2_get_ovector_pointer(data.get());
    size_t n = 0;
    if constexpr (Caps)
      for (int i = 0; i < rc; ++i) n += v[2 * i] != PCRE2_UNSET;
    return {v[0], v[1], n};
  }
};

struct Rust : Iterator<Rust> {
  unique_ptr<rure, decltype(&rure_free)> re{nullptr, rure_free};
  unique_ptr<rure_captures, decltype(&rure_captures_free)> caps{
      nullptr, rure_captures_free};
  size_t slots = 0;

  Rust(View p, Options o) : Iterator{o.unicode} {
    uint32_t flags =
        (o.unicode ? RURE_FLAG_UNICODE : 0) | (o.fold ? RURE_FLAG_CASEI : 0);
    re.reset(rure_compile((const uint8_t*)p.data(), p.size(), flags, nullptr,
                          nullptr));
    if (!re) {
      unique_ptr<rure_error, decltype(&rure_error_free)> err(rure_error_new(),
                                                             rure_error_free);
      re.reset(rure_compile((const uint8_t*)p.data(), p.size(), flags, nullptr,
                            err.get()));
      throw Rejected(rure_error_message(err.get()));
    }
  }

  void prepare(bool captures) {
    if (captures) {
      caps.reset(rure_captures_new(re.get()));
      slots = rure_captures_len(caps.get());
    }
  }

  bool contains(View s) {
    return rure_is_match(re.get(), (const uint8_t*)s.data(), s.size(), 0);
  }

  template <bool Caps>
  Span find(View s, size_t pos) {
    auto p = (const uint8_t*)s.data();
    rure_match m;
    size_t n = 0;
    if constexpr (Caps) {
      if (!rure_find_captures(re.get(), p, s.size(), pos, caps.get()))
        return miss;
      rure_match group;
      for (size_t i = 1; i < slots; ++i)
        n += rure_captures_at(caps.get(), i, &group);
      if (!rure_captures_at(caps.get(), 0, &m))
        throw runtime_error("missing group zero");
      ++n;
    } else if (!rure_find(re.get(), p, s.size(), pos, &m))
      return miss;
    return {m.start, m.end, n};
  }
};

enum class Model { Count, Spans, Captures, Grep, GrepCaptures };

template <class T>
size_t scan(T& re, Model model, View text) {
  size_t total = 0;
  auto capture = [&](View, size_t groups) { total += groups; };
  if constexpr (requires { re.count(text); })
    if (model == Model::Count) return re.count(text);
  if (model == Model::Grep) return rebar::matching_lines(re, text);
  if (model == Model::GrepCaptures) {
    rebar::lines(text,
                 [&](View line) { re.template each<true>(line, capture); });
  } else if (model == Model::Captures)
    re.template each<true>(text, capture);
  else if (model == Model::Spans)
    re.template each<false>(text, [&](View m, size_t) { total += m.size(); });
  else
    re.template each<false>(text, [&](View, size_t) { ++total; });
  return total;
}

// Follow rebar/shared/regexredux, including all intermediate assertions.
template <class T>
struct Redux {
  static constexpr pair<View, size_t> variants[] = {
      {"agggtaaa|tttaccct", 6},           {"[cgt]gggtaaa|tttaccc[acg]", 26},
      {"a[act]ggtaaa|tttacc[agt]t", 86},  {"ag[act]gtaaa|tttac[agt]ct", 58},
      {"agg[act]taaa|ttta[agt]cct", 113}, {"aggg[acg]aaa|ttt[cgt]ccct", 31},
      {"agggt[cgt]aa|tt[acg]accct", 31},  {"agggta[cgt]a|t[acg]taccct", 32},
      {"agggtaa[cgt]|[acg]ttaccct", 43}};
  array<optional<T>, 15> steps;

  Redux() {
    size_t i = 0;
    auto add = [&](View pattern) { steps[i++].emplace(pattern, Options{}); };
    add(R"(>[^\n]*\n|\n)");
    for (auto variant : variants) add(variant.first);
    add("tHa[Nt]");
    add("aND|caN|Ha[DS]|WaS");
    add("a[NSt]|BY");
    add("<[^>]*>");
    add(R"(\|[^|][^|]*\|)");
  }

  void prepare() {
    for (auto& step : steps) step->prepare(false);
  }

  size_t run(View input) {
    size_t i = 0;
    string seq(input);
    auto replace = [&](View to) {
      auto& re = *steps[i++];
      string next;
      next.reserve(seq.size());
      size_t pos = 0;
      re.template each<false>(seq, [&](View m, size_t) {
        size_t at = m.data() - seq.data();
        next.append(seq, pos, at - pos);
        next.append(to);
        pos = at + m.size();
      });
      next.append(seq, pos);
      seq.swap(next);
    };
    verify(seq.size(), 1016745);
    replace("");
    verify(seq.size(), 1000000);
    for (auto variant : variants) {
      auto& re = *steps[i++];
      verify(scan(re, Model::Count, seq), variant.second);
    }
    replace("<4>");
    replace("<3>");
    replace("<2>");
    replace("|");
    replace("-");
    return seq.size();
  }
};

template <class F>
void time_scan(F fn, size_t expected, int rounds) {
  verify(fn(), expected);
  size_t loops = 1;
  // Calibrate once. The calibration is never a ranked observation.
  for (int i = -1; i < rounds;) {
    wait_for_turn(i, loops);
    size_t sum = 0;
    auto start = Clock::now();
    for (size_t j = 0; j < loops; ++j) {
      size_t result = fn();
      asm volatile("" : : "r"(result) : "memory");
      sum += result;
    }
    auto ns = chrono::duration_cast<Ns>(Clock::now() - start).count();
    verify(sum, expected * loops);
    if (i < 0) {
      if (ns < 1000000)
        loops *= 2;
      else
        ++i;
      continue;
    }
    cout << double(ns) / loops << '\n';
    ++i;
  }
}

#ifdef REXC_BENCH_HEAP
int64_t heap_bytes() {
  malloc_statistics_t stats{};
  malloc_zone_statistics(nullptr, &stats);
  return static_cast<int64_t>(stats.size_in_use);
}
#endif

template <class T>
void measure(View model, View pattern, Options opts, View text, size_t expected,
             int rounds) {
  const bool build = model.starts_with("build:");
  const bool search = model.starts_with("search:");
  if (build || search) model.remove_prefix(model.find(':') + 1);
  if (model == "regex-redux") {
    if (build) {
      for (int i = -1; i < rounds; ++i) {
        wait_for_turn(i);
        auto start = Clock::now();
        Redux<T> re;
        auto ns = chrono::duration_cast<Ns>(Clock::now() - start).count();
        re.prepare();
        verify(re.run(text), expected);
        if (i >= 0) cout << ns << '\n';
      }
      return;
    }
    if (search) {
      Redux<T> re;
      re.prepare();
      return time_scan([&] { return re.run(text); }, expected, rounds);
    }
    return time_scan(
        [&] {
          Redux<T> re;
          re.prepare();
          return re.run(text);
        },
        expected, rounds);
  }
  Model kind;
  if (model == "count" || model == "compile")
    kind = Model::Count;
  else if (model == "count-spans")
    kind = Model::Spans;
  else if (model == "count-captures")
    kind = Model::Captures;
  else if (model == "grep")
    kind = Model::Grep;
  else if (model == "grep-captures")
    kind = Model::GrepCaptures;
  else
    throw runtime_error("unknown model");
  const bool caps = kind == Model::Captures || kind == Model::GrepCaptures;
#ifdef REXC_BENCH_HEAP
  // Start after input loading. Include the adapter and its reusable scratch
  // in both samples. Separate mappings do not appear in malloc statistics.
  heap_bytes();
  const auto baseline = heap_bytes();
  auto re = make_unique<T>(pattern, opts);
  re->prepare(caps);
  const auto prepared = heap_bytes();
  for (int i = 0; i < rounds; ++i) verify(scan(*re, kind, text), expected);
  const auto live = heap_bytes();
  size_t code = 0;
  if constexpr (is_same_v<T, Perl>) {
    if (pcre2_pattern_info(re->re.get(), PCRE2_INFO_JITSIZE, &code))
      throw runtime_error("cannot query JIT size");
  } else if constexpr (is_same_v<T, Rex<true>> || is_same_v<T, Rex<false>>) {
    code = rexc::diagnostics::code_size(*re->re);
  }
  cout << prepared - baseline << ',' << live - baseline << ',' << code << '\n';
#else
  if (build || (!search && model == "compile")) {
    for (int i = -1; i < rounds; ++i) {
      wait_for_turn(i);
      auto start = Clock::now();
      T re(pattern, opts);
      auto ns = chrono::duration_cast<Ns>(Clock::now() - start).count();
      re.prepare(caps);
      verify(scan(re, kind, text), expected);
      if (i >= 0) cout << ns << '\n';
    }
    return;
  }
  T re(pattern, opts);
  re.prepare(caps);
  time_scan([&] { return scan(re, kind, text); }, expected, rounds);
#endif
}

string read_file(const char* path) {
  ifstream f(path, ios::binary | ios::ate);
  f.exceptions(ios::badbit | ios::failbit);
  string s(size_t(f.tellg()), '\0');
  f.seekg(0);
  f.read(s.data(), s.size());
  return s;
}

}  // namespace

int main(int argc, char** argv) try {
  blocked = argc == 10 && View(argv[9]) == "--blocked";
  if (argc != 9 && !blocked)
    throw runtime_error(
        "engine model unicode fold pattern text expected rounds [--blocked]");
  View engine = argv[1];
  Options o{View(argv[3]) == "1", View(argv[4]) == "1"};
  auto pattern = read_file(argv[5]), text = read_file(argv[6]);
  auto run = [&]<class T>() {
    measure<T>(argv[2], pattern, o, text, stoull(argv[7]), stoi(argv[8]));
  };
  cout << setprecision(12);
  if (engine == "rexc" && o.unicode)
    run.operator()<Rex<true>>();
  else if (engine == "rexc")
    run.operator()<Rex<false>>();
  else if (engine == "rust")
    run.operator()<Rust>();
  else if (engine == "pcre2")
    run.operator()<Perl>();
  else if (engine == "re2")
    run.operator()<Google>();
  else
    throw runtime_error("unknown engine");
} catch (const Rejected& e) {
  cerr << e.what() << '\n';
  return 2;
} catch (const Mismatch& e) {
  cerr << e.what() << '\n';
  return 3;
} catch (const Limit& e) {
  cerr << e.what() << '\n';
  return 4;
} catch (const exception& e) {
  cerr << e.what() << '\n';
  return 1;
}

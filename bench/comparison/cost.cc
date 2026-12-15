#define PCRE2_CODE_UNIT_WIDTH 8
#include <hs/hs.h>
#include <pcre2.h>
#include <re2/re2.h>
#include <rure.h>

#include <chrono>
#include <iostream>
#include <regex>
#include <rexc/bytes.hh>

namespace {

using namespace std;
using Clock = chrono::steady_clock;
using View = string_view;

struct Case {
  const char* name;
  const char* pattern;
  const char* good;
};

constexpr Case cases[] = {
    {"date", "[0-9]{4}-[0-9]{2}-[0-9]{2}", "2026-12-14"},
    {"identifier", "[A-Za-z_][A-Za-z0-9_]*", "value_123456789abcdef"},
    {"code", "ERROR-[0-9]{4}", "ERROR-1234"},
    {"nested", "(ab|a)+[0-9]*", "aba123"}};

void ensure(bool ok) {
  if (!ok) throw runtime_error("compilation failed");
}

template <class Factory, class Dispose>
void measure(Case c, View name, Factory factory, Dispose dispose) {
  array<double, 101> values;
  double first = 0;
  for (int i = -5; i < 101; ++i) {
    auto t = Clock::now();
    auto r = factory();
    asm volatile("" : : "r"(&r) : "memory");
    double ns = chrono::duration<double, nano>(Clock::now() - t).count();
    if (i == -5) first = ns;
    if (i >= 0) values[i] = ns;
    dispose(r);
  }
  sort(values.begin(), values.end());
  cout << c.name << ',' << name << ',' << first << ',' << values[50] << ','
       << values[25] << ',' << values[75];
}

double reused(const rexc::bytes::Regex& re, View input) {
  ensure(re.test(input));
  array<double, 9> times;
  for (auto& v : times) {
    auto t = Clock::now();
    for (int i = 0; i < 100000; ++i) {
      asm volatile("" : : "r"(input.data()) : "memory");
      bool hit = re.test(input);
      asm volatile("" : : "r"(hit) : "memory");
    }
    v = chrono::duration<double, nano>(Clock::now() - t).count() / 100000;
  }
  sort(times.begin(), times.end());
  return times[4];
}

}  // namespace

int main() {
  cout << "case,engine,first_ns,median_ns,p25_ns,p75_ns,test_ns\n";
  for (auto c : cases) {
    for (auto mode : {rexc::Backend::automatic, rexc::Backend::no_jit}) {
      measure(
          c, mode == rexc::Backend::automatic ? "rexc JIT" : "rexc portable",
          [&] { return rexc::bytes::compile(c.pattern, mode); },
          [&](auto& re) {
            ensure(re &&
                   re->jit_enabled() == (mode == rexc::Backend::automatic));
          });
      auto re = rexc::bytes::compile(c.pattern, mode);
      cout << ',' << reused(*re, c.good) << '\n';
    }
    string pattern = "^" + string(c.pattern) + "$";
    measure(
        c, "PCRE2-JIT",
        [&] {
          int err;
          PCRE2_SIZE pos;
          auto* p = pcre2_compile((PCRE2_SPTR)pattern.data(), pattern.size(), 0,
                                  &err, &pos, nullptr);
          ensure(p && pcre2_jit_compile(p, PCRE2_JIT_COMPLETE) == 0);
          return p;
        },
        pcre2_code_free);
    cout << ",\n";
    RE2::Options opts;
    opts.set_encoding(RE2::Options::EncodingLatin1);
    measure(
        c, "RE2", [&] { return RE2(c.pattern, opts); },
        [](auto& r) { ensure(r.ok()); });
    cout << ",\n";
    measure(
        c, "Rust regex",
        [&] {
          return rure_compile((const uint8_t*)pattern.data(), pattern.size(), 0,
                              nullptr, nullptr);
        },
        [](auto* p) {
          ensure(p);
          rure_free(p);
        });
    cout << ",\n";
    measure(
        c, "Vectorscan",
        [&] {
          hs_database_t* db = nullptr;
          hs_compile_error_t* err = nullptr;
          ensure(hs_compile(pattern.c_str(), HS_FLAG_SINGLEMATCH, HS_MODE_BLOCK,
                            nullptr, &db, &err) == HS_SUCCESS);
          return db;
        },
        hs_free_database);
    cout << ",\n";
    measure(
        c, "std::regex",
        [&] { return regex(c.pattern, regex::ECMAScript | regex::optimize); },
        [](auto&) {});
    cout << ",\n";
  }
}

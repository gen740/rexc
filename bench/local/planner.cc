// Adjacent-case timing diagnostic. Correctness failures are fatal.
// Timing cliffs are warnings because shared CI hosts can be noisy.
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <rexc/dynamic.hh>
#include <string>

using namespace std;
using Clock = chrono::steady_clock;

static double median_ns(auto call) {
  array<double, 7> samples;
  for (auto& ns : samples) {
    int runs = 1;
    for (;;) {
      auto start = Clock::now();
      for (int i = 0; i < runs; ++i) {
        auto value = call();
        asm volatile("" : : "g"(&value) : "memory");
      }
      auto elapsed =
          chrono::duration<double, nano>(Clock::now() - start).count();
      if (elapsed >= 20000 || runs >= 65536) {
        ns = elapsed / runs;
        break;
      }
      runs *= 2;
    }
  }
  sort(samples.begin(), samples.end());
  return samples[3];
}

struct Series {
  string name;
  int previous = 0;
  double build = 0, scan = 0;

  void check(int n, string_view metric, double& last, double ns) {
    if (last && (ns >= 2 * last || last >= 2 * ns))
      cerr << "warning " << name << ' ' << metric << ' ' << previous << " -> "
           << n << " (" << last << " -> " << ns << " ns)\n";
    cout << name << ',' << n << ',' << metric << ',' << ns << '\n';
    last = ns;
  }

  void measure(int n, string_view metric, auto call, size_t divisor = 1) {
    check(n, metric, scan, median_ns(call) / divisor);
    previous = n;
  }

  auto point(int n, const string& pattern, const string& text, auto compile,
             bool vary_input = false) {
    auto re = compile(pattern);
    if (!re || re->search(text)) throw runtime_error(name + " expected a miss");
    if (!vary_input)
      check(n, "compile", build, median_ns([&] { return compile(pattern); }));
    // Warm search excludes deferred construction. Compare cost per byte
    // across input sizes, so doubling the work is not itself a warning.
    measure(
        n, vary_input ? "search_ns_per_byte" : "search",
        [&] { return re->search(text); }, vary_input ? text.size() : 1);
    return re;
  }
};

int main() {
  cout << "series,parameter,metric,ns\n";
  auto bytes = [](string_view s) { return rexc::bytes::compile(s); };
  auto utf8 = [](string_view s) { return rexc::compile(s); };
  Series gaps{"gap"}, arms{"branches"}, near{"branches-near"},
      dense{"branches-dense"};
  string text(4096, 'x'), words, misses, hits;
  for (int i = 0; i < 512; ++i) {
    misses += "word10x ";
    hits += "word101 ";
  }
  for (int i = 1; i <= 100; ++i) {
    auto gap = ".{0," + to_string(i) + "}";
    gaps.point(i, "AB" + gap + "CD|CD" + gap + "AB", text, bytes);
  }
  for (int i = 1; i <= 64; ++i) {
    if (i > 1) words += '|';
    words += "word" + to_string(100 + i);
    if (i < 2) continue;
    auto re = arms.point(i, words, text, bytes);
    auto count = [&] { return re->find_all(hits).count(); };
    if (re->search(misses) || count() != 512)
      throw runtime_error("unexpected literal list result");
    near.measure(i, "search", [&] { return re->search(misses); });
    dense.measure(i, "count", count);
  }
  for (string unit : {"x", "ж", "あ"}) {
    Series sizes{"utf8-" + to_string(unit.size())};
    string subject;
    for (int n = 16; n <= 65536; n *= 2) {
      while (subject.size() + unit.size() <= size_t(n)) subject += unit;
      sizes.point(n, unit + "!", subject + string(n - subject.size(), ' '), utf8,
                  true);
    }
  }
}

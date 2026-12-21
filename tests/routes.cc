#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <rexc/diagnostics.hh>

namespace {

using namespace rexc::detail;
using namespace rexc::diagnostics;

constexpr bool policy_contracts() {
  using Filter = EntryPlan::Filter;
  using Step = SearchPolicy::FilterStep;
  for (auto f : {Filter::none, Filter::guarded, Filter::witness})
    for (size_t n : {0, 255, 256, 257, 511, 512, 513})
      for (size_t pos : {size_t{0}, size_t{1}, n}) {
        auto step = SearchPolicy::filter(f, n, pos);
        if (step == Step::witness && (pos || f == Filter::none)) return false;
        if (step == Step::heads && f != Filter::guarded) return false;
      }
  bool exercised = false;
  for (unsigned mask = 0; mask < 64; ++mask) {
    WitnessFacts facts{bool(mask & 1), bool(mask & 2),  bool(mask & 4),
                       bool(mask & 8), bool(mask & 16), bool(mask & 32)};
    for (size_t n : {0, 511, 512, 513, 65536}) {
      if (!SearchPolicy::use_span_rows(facts, n)) continue;
      if (facts.captures || facts.assertions) return false;
      exercised = true;
    }
  }
  return exercised;
}

static_assert(policy_contracts());

// A legal endpoint has no copy of its tail in the preceding step-1
// bytes. The filter can return earlier candidates for the verifier.
void check_tail_skips() {
  auto check = [](View text, size_t step, size_t pos, char tail) {
    size_t first = View::npos;
    for (size_t i = pos; i < text.size(); ++i) {
      if (text[i] != tail) continue;
      if (text.substr(i + 1 - step, step - 1).find(tail) == View::npos) {
        first = i;
        break;
      }
    }
    for (auto q : {next_tail<true>(text, pos, tail, step),
                   next_tail<false>(text, pos, tail, step)}) {
      assert(pos <= q && q <= first);
      assert(q == View::npos || (q < text.size() && text[q] == tail));
    }
  };
  for (unsigned bits = 0; bits < 4096; ++bits) {
    std::string text(12, 'a');
    for (unsigned i = 0; i < 12; ++i)
      if (bits & (1u << i)) text[i] = 'x';
    for (size_t step = 1; step <= 12; ++step)
      for (size_t pos = step - 1; pos <= text.size(); ++pos)
        check(text, step, pos, 'x');
  }
  // End the dense prefix at every offset around a group of four probes.
  for (size_t step : {3, 4, 7, 8, 9, 15, 24, 82, 128, 255}) {
    for (size_t period : {1, 2, 3, 4}) {
      std::string prefix;
      for (size_t n = 0; n <= 10 * step; ++n) {
        prefix += n % period ? '\xfe' : '\xff';
        auto text = prefix + std::string(step - 1, 'a') + '\xff';
        check(text, step, step - 1, '\xff');
      }
    }
    // A single missing tail can make an endpoint inside a packet legal.
    std::string dense(12 * step, 'x');
    for (size_t i = step; i <= 9 * step; ++i) {
      dense.replace(i, step - 1, step - 1, 'y');
      check(dense, step, step - 1, 'x');
      dense.replace(i, step - 1, step - 1, 'x');
    }
  }
}

// Exhaust a small alphabet, including failed delimiters and restarts inside
// either run. Ordered threads do not use Candidate or the dispatch planner.
void check_skips(View pattern) {
  Compiler compiler{pattern, true};
  compiler.parse();
  const auto& p = compiler.p;
  const Candidate candidates(p);
  assert(candidates.first >= 0 && candidates.byte >= 0);
  std::vector<size_t> scratch;
  for (size_t n = 0; n <= 6; ++n) {
    std::string s(n, ' ');
    for (size_t k = 0; k < (size_t{1} << (2 * n)); ++k) {
      for (size_t i = 0; i < n; ++i) s[i] = "abH!"[(k >> (2 * i)) & 3];
      for (size_t pos = 0; pos <= n; ++pos) {
        Capture expected[Names::compact]{};
        LargePlan::threads(p, s, Mode::search, pos, expected, scratch,
                           LargePlan::Bytes{p});
        const size_t first =
            expected[0] ? size_t(expected[0]->data() - s.data()) : View::npos;
        const auto q = candidates.next(p, s, pos);
        assert(pos <= q && q <= first);
        if (q == first) continue;
        assert(q < n);
        const auto resume = candidates.after_failure(p, s, q);
        assert(q < resume && resume <= n && resume <= first);
      }
    }
  }
}

auto checked_trace(const auto& re, View text, size_t pos = 0) {
  auto traced = trace_search(re, text, pos);
  assert(!traced.path.empty());
  auto normal = re.search(text, pos);
  assert(bool(traced.match) == bool(normal));
  for (size_t i = 0; i <= re.capture_count(); ++i) {
    assert(traced.match[i] == normal[i]);
    if (normal[i]) assert(traced.match[i]->data() == normal[i]->data());
  }
  return traced;
}

}  // namespace

int main() {
  check_tail_skips();
  check_skips("(a+)H!");
  check_skips("(a+)(b+)H!");
  check_skips("[ab]+H!");
  auto re = rexc::bytes::compile("[a-z]+[ ]+H", rexc::no_jit);
  assert(re);
  auto entries = plan(*re);
  assert(!entries.contains.empty() && !entries.find_all.empty());
  assert(entries.filter != "none");
  for (size_t n : {255, 256, 511, 512, 513}) {
    auto text = std::string(n - 10, '.') + " singing H";
    auto trace = checked_trace(*re, text);
    assert(trace.match.view() == "singing H");
    assert((trace.path.find("byte witness") != std::string::npos) == (n >= 256));
    assert(checked_trace(*re, text, 1).path.find("byte witness") ==
           std::string::npos);
    checked_trace(*re, text, text.size() + 1);
  }
  auto bytes = rexc::bytes::compile("(?<a>a+)(b*)H(!)?");
  assert(bytes);
  auto match = checked_trace(*bytes, "aaH aaH", 1).match;
  assert(match["a"] == "a" && match[2] == "" && !match[3]);
  auto unicode = rexc::compile(R"((\p{Han}+)(\p{Hiragana}{2,}))");
  assert(unicode);
  for (auto pos : {0, 1, 3, 12}) checked_trace(*unicode, "猫です 猫です", pos);
  auto literal = rexc::compile("abc");
  assert(literal);
  assert(checked_trace(*literal, "abc").path.starts_with("byte lowering -> "));
  auto empty = rexc::bytes::compile("a*");
  assert(empty);
  assert(checked_trace(*empty, "b", 1).match.view().empty());
}

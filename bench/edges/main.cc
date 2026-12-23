#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <rure.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#ifdef REXC_EDGE_STATIC
#include <rexc/static.hh>
#else
#include <rexc/dynamic.hh>
#endif
#include <stdexcept>

#include "corpora.hh"
#include "rounds.hh"

namespace {

using namespace edges;

struct Answer {
  size_t n = 0;
  std::array<Span, 4> spans{};
  bool operator==(const Answer&) const = default;
};

template <class Re>
Answer run(Re& re, const Case& c) {
  if (c.op == Op::test) return {re.test(c.text)};
  if (c.op == Op::contains) return {re.contains(c.text)};
  if (c.op == Op::count) return {re.find_all(c.text).count()};
  auto hit = c.op == Op::match    ? re.match(c.text)
             : c.op == Op::prefix ? re.prefix(c.text)
                                  : re.search(c.text);
  Answer result;
  if (!hit) return result;
  result.n = re.capture_count() + 1;
  for (size_t i = 0; i < result.n; i++) {
    auto g = hit[i];
    if (!g) throw std::runtime_error("missing capture");
    auto at = size_t(g->data() - c.text.data());
    result.spans.at(i) = {at, at + g->size()};
  }
  return result;
}

struct Rust {
  std::unique_ptr<rure, decltype(&rure_free)> re{nullptr, rure_free};
  std::unique_ptr<rure_captures, decltype(&rure_captures_free)> caps{
      nullptr, rure_captures_free};
  size_t slots;

  Rust(const string& pattern, bool bytes) {
    re.reset(rure_compile((const uint8_t*)pattern.data(), pattern.size(),
                          bytes ? 0 : RURE_FLAG_UNICODE, nullptr, nullptr));
    if (!re) throw std::runtime_error("Rust rejected pattern");
    caps.reset(rure_captures_new(re.get()));
    slots = rure_captures_len(caps.get());
  }

  Answer operator()(const Case& c) {
    auto p = (const uint8_t*)c.text.data();
    auto n = c.text.size();
    if (c.op == Op::test || c.op == Op::contains)
      return {rure_is_match(re.get(), p, n, 0)};
    Answer a;
    rure_match m;
    if (c.op == Op::count) {
      size_t pos = 0;
      while (rure_find(re.get(), p, n, pos, &m)) {
        if (m.start == m.end) throw std::runtime_error("empty count match");
        ++a.n;
        pos = m.end;
      }
    } else if (slots == 1) {
      if (rure_find(re.get(), p, n, 0, &m)) {
        a.n = 1;
        a.spans[0] = {m.start, m.end};
      }
    } else if (rure_find_captures(re.get(), p, n, 0, caps.get())) {
      a.n = slots;
      for (size_t i = 0; i < slots; i++) {
        if (!rure_captures_at(caps.get(), i, &m))
          throw std::runtime_error("Rust missing group");
        a.spans.at(i) = {m.start, m.end};
      }
    }
    return a;
  }
};

struct Perl {
  std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)> re{nullptr,
                                                             pcre2_code_free};
  std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data{
      nullptr, pcre2_match_data_free};
  std::unique_ptr<pcre2_jit_stack, decltype(&pcre2_jit_stack_free)> stack{
      pcre2_jit_stack_create(32768, 8388608, nullptr), pcre2_jit_stack_free};
  std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)> ctx{
      pcre2_match_context_create(nullptr), pcre2_match_context_free};

  Perl(const string& pattern, bool bytes) {
    int error;
    size_t at;
    re.reset(pcre2_compile((PCRE2_SPTR)pattern.data(), pattern.size(),
                           bytes ? 0 : PCRE2_UTF | PCRE2_UCP, &error, &at,
                           nullptr));
    if (!re || pcre2_jit_compile(re.get(), PCRE2_JIT_COMPLETE))
      throw std::runtime_error("JIT rejected pattern");
    data.reset(pcre2_match_data_create_from_pattern(re.get(), nullptr));
    pcre2_jit_stack_assign(ctx.get(), nullptr, stack.get());
  }

  Answer operator()(const Case& c) {
    Answer a;
    size_t pos = 0;
    do {
      auto rc = pcre2_jit_match(re.get(), (PCRE2_SPTR)c.text.data(),
                                c.text.size(), pos, 0, data.get(), ctx.get());
      if (rc == PCRE2_ERROR_NOMATCH) break;
      if (rc <= 0)
        throw std::runtime_error("JIT match error " + std::to_string(rc));
      if (c.op == Op::test || c.op == Op::contains) return {1};
      auto v = pcre2_get_ovector_pointer(data.get());
      if (c.op != Op::count) {
        a.n = rc;
        for (int i = 0; i < rc; i++) a.spans.at(i) = {v[2 * i], v[2 * i + 1]};
        return a;
      }
      if (v[0] == v[1]) throw std::runtime_error("empty count match");
      ++a.n;
      pos = v[1];
    } while (true);
    return a;
  }
};

template <class Re>
void measure(Re& re, const Case& c) {
  string pattern(c.pattern);
  if (c.op == Op::match || c.op == Op::test)
    pattern = "\\A(?:" + pattern + ")\\z";
  if (c.op == Op::prefix) pattern = "\\A(?:" + pattern + ")";
  Rust rust(pattern, c.bytes);
  Perl perl(pattern, c.bytes);
  Answer expected;
  if (c.op == Op::test || c.op == Op::contains)
    expected.n = !c.groups.empty();
  else if (c.op == Op::count)
    expected.n = c.count;
  else {
    expected.n = c.groups.size();
    std::copy(c.groups.begin(), c.groups.end(), expected.spans.begin());
  }
  constexpr string_view operations[] = {"test",   "match", "prefix",
                                        "search", "count", "contains"};
#ifdef REXC_EDGE_STATIC
  constexpr string_view engine = "rexc-static";
#else
  constexpr string_view engine = "rexc";
#endif
  constexpr string_view engines[] = {engine, "rust", "pcre2-jit"};
  measure_rounds(
      engines, expected,
      [&](int id, auto batch) {
        if (!id) batch([&] { return run(re, c); });
        if (id == 1) batch([&] { return rust(c); });
        if (id == 2) batch([&] { return perl(c); });
      },
      [&] {
        std::cout << c.name << ',' << (c.bytes ? "bytes" : "unicode") << ','
                  << operations[int(c.op)] << ','
                  << std::quoted(string(c.pattern), '"', '"') << ','
                  << c.text.size();
      });
}

#ifdef REXC_EDGE_STATIC
template <bool Bytes, rexc::Literal P>
bool try_pattern(const Case& c) {
  if (Bytes != c.bytes || P.view() != c.pattern) return false;
  if constexpr (Bytes)
    measure(rexc::bytes::regex<P>, c);
  else
    measure(rexc::regex<P>, c);
  return true;
}
#endif

void compare(const Case& c) {
#ifdef REXC_EDGE_STATIC
#include "patterns.inc"
  throw std::runtime_error("missing static pattern");
#else
  if (c.bytes) {
    auto re = rexc::bytes::compile(c.pattern);
    if (!re) throw std::runtime_error("byte compile");
    measure(*re, c);
  } else {
    auto re = rexc::compile(c.pattern);
    if (!re) throw std::runtime_error("Unicode compile");
    measure(*re, c);
  }
#endif
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 2) return 2;
  std::string_view selected = argc == 2 ? argv[1] : "main";
  for (auto corpus : edges::corpora) {
    if (corpus.name != selected) continue;
    std::cout
        << "case,mode,operation,pattern,bytes,engine,median_ns,ns1,ns2,ns3,"
           "ns4,ns5,ns6,ns7\n";
    for (auto& c : corpus.make()) {
      try {
        compare(c);
      } catch (const std::exception& e) {
        std::cerr << c.name << " " << e.what() << '\n';
        return 1;
      }
    }
    return 0;
  }
  return 2;
}

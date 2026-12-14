#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <random>
#include <rexc/rexc.hh>

using namespace std::literals;
using namespace rexc::detail;

static_assert(rexc::regex<"Sher[a-z]+|Hol[a-z]+">.search("Sher!Holmes").view() ==
              "Holmes");
static_assert(rexc::regex<"[ab]+aba">.search("xabababa").view() == "abababa");
static_assert(rexc::regex<" [ab]{0,3}ab ">.search(" aaaab ").view() ==
              " aaaab ");
static_assert(!rexc::regex<" [ab]{0,3}ab ">.search(" aaaaab "));

template <rexc::Literal Pattern>
void compare(const std::string& text, size_t start) {
  constexpr auto fixed = rexc::regex<Pattern>;
  auto re = rexc::compile(Pattern.view());
  assert(re);
  auto p = Compiler{Pattern.view()}.build();
  std::vector<size_t> scratch(4 * p.code.size() * p.names.size());
  Capture expected[33]{};
  execute(p, text, Mode::search, start, scratch.data(), expected);
  auto check = [&](auto match) {
    for (size_t i = 0; i < p.names.size(); ++i) {
      auto v = match[i];
      assert(v == expected[i]);
      if (v) assert(v->data() == expected[i]->data());
    }
  };
  check(fixed.search_from(text, start));
  check(re->search_from(text, start));
}

int main() {
  // Exhaust every lane, including overlapping false hits, the last legal
  // two-stream load, and a high byte that is negative on signed-char hosts.
  for (size_t width : {15, 16, 17, 31, 32, 33, 63, 64, 65, 128, 129}) {
    for (size_t pos = 0; pos <= width; ++pos) {
      std::string text(width + 3, 'a');
      if (pos < width) text[pos + 3] = char(255);
      size_t expected = pos < width ? pos : View::npos;
      assert(scan_pair<false>(text, 0, width - 1, 'a', 255, 3) == expected);
      assert(scan_pair<true>(text, 3, width + 2, 0, 255) ==
             (expected == View::npos ? expected : expected + 3));
    }
  }
  std::mt19937 rng(71);
  for (int i = 0; i < 80; ++i) {
    std::string s(600, 'x');
    for (int j = 0; j < 200; ++j) s += "aababc "[rng() % 7];
    auto offset = rng() % 100;
    compare<"ab[a-c]+|a[a-c]+">(s, offset);
    compare<"a[a-c]+|ab[a-c]+">(s, offset);
    compare<"[ab]+aba">(s, offset);
    compare<" [ab]{0,5}ab ">(s, offset);
    compare<"(?:a|ab)+c|ab">(s, offset);
    compare<"[abc]{2,8}bc|a+b">(s, offset);
    compare<"(?:ab|a)*b?">(s, offset);
    compare<"[^x]+abc|[a-c]*c">(s, offset);
    compare<"a+$|b+c">(s, offset);
    compare<"(ab|a)+c">(s, offset);
    compare<"[ab](?:b|cc)+c">(s, offset);
    compare<"[ab][^ab]{0,5}[ c][ab]">(s, offset);
    compare<".bc(a|b)*$">(s, offset);
    compare<"^.[ac](a|b)*$">(s, 0);
  }
  for (size_t i = 0; i <= 64; ++i) {
    std::string s(i, 'x');
    s += "\xffw";
    compare<"(?i)abc">(std::string(97, 'x') + "aXcABc", i);
    compare<"aqj">(std::string(97, 'x') + "aqj", i);
    compare<"aqj">(std::string(96, 'x') + "axj", i);
    compare<"aqj">(std::string(i, 'a') + "axjaqj", 0);
    compare<".[xy]a..b">(s + "xxa12b", 0);
    compare<"[ab][^ab]{0,5}[ c][ab]">(s + "acb", i / 2);
    compare<"[abcdw]">(s, 0);
    compare<"[abcdw]">(s, i + 2);
    compare<"[abcdw]">(s, i + 3);
    compare<"[^x]">(s, 0);
  }
  for (auto s : {"abcdede", "abc", "xabcd", "abce!", "abcdeabc", "abced"}) {
    for (size_t i = 0; i <= std::string_view(s).size() + 1; ++i) {
      compare<"^.bc(d|e)*$">(s, i);
      compare<".bc(d|e)*$">(s, i);
      compare<".bc(c|d)*$">(s, i);
    }
  }
  constexpr auto anchored = rexc::regex<"^.bc(d|e)*$">;
  static_assert(anchored.match("abcde").group<1>() == "e");
  static_assert(!anchored.prefix("abcde!"));
  static_assert(!anchored.search("abc")[1]);
  auto end = rexc::compile(".bc(d|e)*$");
  assert(end->prefix("abcde")[1] == "e");
  assert(!end->prefix("xabcde"));
  assert(!end->match("xabcde"));
  for (size_t n : {0, 1, 29, 30, 31, 32, 64}) {
    std::string s = std::string(550, 'x') + "'" + std::string(n, 'a') + "!'q?'";
    compare<R"(["'][^"']{0,30}[?!.]["'])">(s, 0);
    compare<R"(["'][^"']{0,30}[?!.]["'])">(s, 551);
  }
  // Check that the subset cache is used, and that oversized closures
  // request a fresh search without publishing a partial result.
  auto p = Compiler{"(?:ab|a)+c|ab"}.build();
  Capture result;
  assert(LazySearch::search(p, "xxabac", 0, &result) && result == "abac");
  p = Compiler{"[ab]{0,40}c"}.build();
  result.reset();
  assert(!LazySearch::search(p, "abc", 0, &result) && !result);
  auto big = rexc::compile("[ab]{0,40}c");
  assert(big->search(std::string(1024, 'x') + "abc").view() == "abc");
}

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
  auto check = [&](Capture v) {
    assert(v == expected[0]);
    if (v) assert(v->data() == expected[0]->data());
  };
  check(fixed.search_from(text, start)[0]);
  check(re->search_from(text, start)[0]);
}

int main() {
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
  }
  for (size_t i = 0; i <= 64; ++i) {
    std::string s(i, 'x');
    s += "\xffw";
    compare<"[abcdw]">(s, 0);
    compare<"[abcdw]">(s, i + 2);
    compare<"[abcdw]">(s, i + 3);
    compare<"[^x]">(s, 0);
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

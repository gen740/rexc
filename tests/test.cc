#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include <ranges>
#include <regex>
#include <rexc/rexc.hh>

using namespace std::literals;
constexpr auto date =
    rexc::regex<R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))">;
constexpr auto input = "2026-12-14"sv;
static_assert(date(input));
static_assert(!rexc::regex<"a^">.test("a"));
static_assert(!rexc::regex<"a$">.prefix("aa"));
static_assert(rexc::regex<"a$">.search("ba").view() == "a");
static_assert(rexc::regex<"(.){2}">.match("ab").group<1>() == "b");
static_assert(!rexc::regex<"(x){0}">.match("")[1]);
static_assert(rexc::regex<"a{2,}">.search("abaa").view() == "aa");
static_assert(rexc::regex<"(a|b)+">.test("ab"));
static_assert(!rexc::regex<"(a|b)+">.test("ab!"));
static_assert(date.match(input).group<"year">() == "2026");
static_assert(date.match(input).group<2>() == "12");
static_assert(rexc::regex<"([ab]+)c">.search("xabc").group<1>() == "ab");
static_assert(std::ranges::input_range<decltype(date.find_all(""))>);
static_assert(std::predicate<decltype(date), std::string_view>);

static_assert(date.capture_count() == 3);
static_assert(date.match(input)["year"] == "2026");
static_assert(!date.match(input)["missing"]);
static_assert(!rexc::regex<"(?<x>a)?b">.match("b")["x"]);

void examples(const auto& re) {
  assert(re.capture_count() == 3);
  assert(rexc::test(re, input));
  assert(rexc::prefix(re, "2026-12-14!").view() == input);
  assert(re.match(input)["year"] == "2026");
  assert(!re.match(input)["unknown"]);
  assert(!re.match("bad")["year"]);
  assert(re.search_from("2026-12-14 2027-01-01", 1)["year"] == "2027");
  assert(!re.search_from(input, input.size() + 1));
  assert(re.test(input) && !re.test("2026-12-1"));
  assert(rexc::match(re, input).view() == input);
  assert(!re.match("2026-12-14!"));
  assert(re.prefix("2026-12-14!").view() == input);
  assert(!re.prefix("a2026-12-14"));
  assert(rexc::search(re, "a2026-12-14!")[1] == "2026");
  auto text = "2026-12-14 2027-01-01"sv;
  int i = 0;
  for (auto m : rexc::find_all(re, text)) {
    assert(m.view().data() == text.data() + 11 * i);
    ++i;
  }
  assert(i == 2);
}

// Exhaust small binary strings against an independent implementation.
void compare(const char* pattern) {
  const std::regex expected(pattern);
  auto r = rexc::compile(pattern);
  assert(r);
  for (int k = 1; k < 256; ++k) {
    std::string s;
    for (int j = k; j > 1; j /= 2) s += j % 2 ? 'a' : 'b';
    std::smatch m;
    bool full = std::regex_match(s, m, expected);
    assert(full == r->test(s));
    assert(full == bool(r->match(s)));
    auto check = [&](auto got, bool ok) {
      assert(bool(got) == ok);
      if (ok)
        for (size_t i = 0; i < m.size(); ++i) {
          assert(m[i].matched == got[i].has_value());
          if (m[i].matched) assert(m[i].str() == got[i].value());
        }
    };
    check(r->search(s), std::regex_search(s, m, expected));
    check(r->prefix(s),
          std::regex_search(s, m, expected,
                            std::regex_constants::match_continuous));
  }
}

static_assert(rexc::regex<"a:a:|a:">.search("xa:a:").view() == "a:a:");
static_assert(rexc::regex<"a:|a:a:">.search("xa:a:").view() == "a:");
static_assert(rexc::regex<"b:|ab:c:">.search("xab:c:").view() == "ab:c:");
static_assert(rexc::regex<"(?:)*">.test(""));
static_assert(rexc::regex<"[0-9]X[0-9]">.search("1XX2X3").view() == "2X3");
static_assert(rexc::regex<"[A-Z][a-z]*">.test("Abcdefghijklmnopqrstuvwxyz"));

void check_fast_paths() {
  constexpr auto id = rexc::regex<"[A-Za-z_][A-Za-z0-9_]*">;
  auto compiled = rexc::compile("[A-Za-z_][A-Za-z0-9_]*");
  // Exercise both overlapping loads at every vector boundary, including
  // non-ASCII bytes whose low seven bits would otherwise pass the test.
  for (size_t len = 0; len <= 96; ++len) {
    std::string input(len, 'a');
    assert(id.test(input) == (len != 0) && compiled->test(input) == (len != 0));
    for (size_t j = 0; j < len; ++j) {
      input[j] = static_cast<char>(0xe1);
      assert(!id.test(input) && !compiled->test(input));
      input[j] = '9';
      assert(id.test(input) == (j != 0) && compiled->test(input) == (j != 0));
      input[j] = 'a';
    }
  }
  auto ascii = rexc::compile("^[a-z]{2}[0-9]$");
  auto mix = rexc::compile("a[bxy]");
  for (int b = 0; b < 256; ++b) {
    std::string input = "aa0";
    input[1] = static_cast<char>(b);
    assert(ascii->test(input) == (b >= 'a' && b <= 'z'));
    input.pop_back();
    assert(mix->test(input) == (b == 'b' || b == 'x' || b == 'y'));
    input.resize(64, 'a');
    input[37] = input[1];
    input[1] = 'a';
    bool ok = (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') ||
              (b >= '0' && b <= '9') || b == '_';
    assert(id.test(input) == ok && compiled->test(input) == ok);
  }
  auto words = rexc::compile("b:|ab:c:|d:");
  std::string_view input = "---ab:c:b:d:";
  auto first = words->search(input);
  assert(first.view() == "ab:c:" && first.view().data() == input.data() + 3);
  assert(std::ranges::distance(words->find_all(input)) == 3);
  auto fixed = rexc::compile("(.){2}(a){0}");
  assert(fixed->match("ab")[1] == "b" && !fixed->match("ab")[2]);
  assert(!rexc::compile("a^")->test("a"));
  assert(!rexc::compile("a$b")->test("ab"));
  assert(rexc::compile("(?:)*")->search("a"));
  assert(rexc::compile("[0-9]X[0-9]")->search("1XX2X3").view() == "2X3");
  assert(rexc::compile("a\\0|b\\0")->search("ab\0"sv).view() == "b\0"sv);
}

void check_literals() {
  constexpr auto words = rexc::regex<"abc|ab|XY|q">;
  auto runtime = rexc::compile("abc|ab|XY|q");
  for (int n = 0; n < 130; ++n) {
    std::string s(n, '0');
    assert(!words.search(s) && !runtime->search(s));
    s += "abcXYq";
    assert(words.search(s).view() == "abc" &&
           runtime->search(s).view() == "abc");
    assert(std::ranges::distance(words.find_all(s)) == 3);
    assert(std::ranges::distance(runtime->find_all(s)) == 3);
  }
  std::string binary(80, 'a');
  binary[53] = static_cast<char>(0xff);
  assert(rexc::regex<R"(b|\xff)">.search(binary).view().data() ==
         binary.data() + 53);
  static_assert(rexc::regex<"(?i)[^a-z]+">.test("123"));
  static_assert(!rexc::regex<"(?i)[^a-z]+">.test("AB"));
  static_assert(rexc::regex<"[[:digit:]]+">.test("123"));
  static_assert(rexc::regex<"(a*)*">.prefix("x")[1] == "");
}

int main() {
  static_assert(rexc::regex<"a*?">.prefix("aaa").view().empty());
  static_assert(rexc::regex<"a+?">.prefix("aaa").view() == "a");
  static_assert(rexc::regex<"a{2,4}?">.prefix("aaaa").view() == "aa");
  static_assert(rexc::regex<"a??b">.search("aabb").view() == "ab");
  static_assert(rexc::regex<"(a+?)(a*)">.match("aaa").group<2>() == "aa");
  static_assert(rexc::regex<"a.*?b">.search("xa1b2b").view() == "a1b");
  static_assert(rexc::regex<R"(\bword\b)">.test("word"));
  static_assert(!rexc::regex<R"(\b)">.test(""));
  static_assert(!rexc::regex<R"(\bword)">.search_from("sword", 1));
  static_assert(rexc::regex<"a(?i:b)c">.test("aBc"));
  static_assert(!rexc::regex<"a(?i:b)c">.test("aBC"));
  static_assert(rexc::regex<"a(?i)bC">.test("aBc"));
  static_assert(!rexc::regex<"a(?i)bC">.test("ABc"));
  static_assert(!rexc::regex<"(a(?i)b)c">.test("aBC"));
  for (auto backend : {rexc::Backend::automatic, rexc::Backend::portable}) {
    auto lazy = rexc::compile("(<.*?>)(.*?)$", backend);
    assert(lazy && lazy->match("<a><b>")[1] == "<a>");
    assert(lazy->match("<a><b>")[2] == "<b>");
    assert(rexc::compile("a+?", backend)->match("aaa").view() == "aaa");
    assert(rexc::compile("a{1,}?", backend)->search("aaa").view() == "a");
    auto words = rexc::compile(R"(\b(?i:word)\b)", backend);
    assert(words && words->test("WORD") && !words->test("word_"));
    assert(!words->search_from("sword", 1));
    assert(words->search("word2 _word WoRd!").view() == "WoRd");
    assert(words->search("\xffword\0"sv).view() == "word");
    assert(std::ranges::distance(
               rexc::compile(R"(\b)", backend)->find_all("a b")) == 4);
    auto flags = rexc::compile("x(?i:ab|cd)y(?i)z", backend);
    assert(flags && flags->test("xCDyZ") && !flags->test("xCDYZ"));
    assert(rexc::compile(R"([\b])", backend)->test("\b"));
  }
  for (auto bad : {R"(\b+)", "a*??", "(?i:x", "(?i)*", "(?z:x)"})
    assert(!rexc::compile(bad));
  check_literals();
  check_fast_paths();
  auto [full, y, mo, d] = date.match(input);
  assert(y == "2026" && mo == "12" && d == "14" && full == input);
  auto re = rexc::compile(R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))");
  assert(re);
  std::cout << "native DFA " << re->jit_enabled() << std::endl;
  examples(date);
  examples(*re);
  auto named = rexc::compile("(?<a>a)?(?<b>b*)")->match("");
  assert(named && !named["a"] && named["b"] == "" && !named["unknown"] &&
         !named[9]);
  assert(re->search(input)["year"] == "2026");
  auto many = rexc::compile("(a)(b)(c)(d)(e)(f)(g)(h)(?<last>i+)");
  rexc::Captures caps;
  assert(many->search("abcdefghii", caps)["last"] == "ii");
  assert(!many->search("x", caps));
  assert(many->search("abcdefghi")[9] == "i");
  assert(std::ranges::distance(rexc::regex<"">.find_all("abc")) == 4);
  assert(std::ranges::distance(rexc::regex<"^">.find_all("abc")) == 1);
  assert(std::ranges::distance(rexc::compile("a*")->find_all("baa")) == 3);
  assert(rexc::regex<"$">.search("a").view().empty());
  assert(rexc::regex<"a|ab">.match("ab").view() == "ab");
  assert(rexc::regex<"a|ab">.prefix("ab").view() == "a");
  assert(rexc::regex<"[a-z]+">.search("!abc!").view() == "abc");
  assert(rexc::regex<R"(\0.)">.test("\0\xff"sv));
  assert(rexc::regex<R"(\S+\s\D+\W)">.test("23 ab!"));
  assert(!rexc::regex<"(a|aa)*b">.search(std::string(100000, 'a')));
  for (auto bad : {"(", ")", "[z-a]", "[]", "a{3,1}", "(?<x>.)(?<x>.)", "\\",
                   "\\1", "a**", "(?=b)", "a{999999}", "a{2", "[a", "(?<>a)"}) {
    auto error = rexc::compile(bad);
    assert(!error && !error.error().detail.empty() &&
           error.error().offset <= std::string_view(bad).size());
  }
  for (auto backend : {rexc::Backend::portable, rexc::Backend::automatic}) {
    for (unsigned count : {32, 33, 88, 128, 256, 257}) {
      std::string many;
      for (unsigned i = 1; i < count; ++i) many += "(a)";
      many += "(?P<last>b)";
      auto big = rexc::compile(many, backend);
      if (count > 256) {
        assert(!big);
        continue;
      }
      assert(big && big->capture_count() == count);
      std::string input(count - 1, 'a');
      input += 'b';
      assert(big->test(input));
      auto hit = big->match(input);
      assert(hit && hit["last"] == "b" && !hit[count + 1]);
      for (unsigned i = 1; i <= count; ++i)
        assert(hit[i] && hit[i]->data() == input.data() + i - 1);
      rexc::Captures scratch;
      assert(big->search(input, scratch)[count] == "b");
      auto choice = rexc::compile("(?:" + many + "|z)+", backend);
      assert(choice && !choice->match("z")["last"]);
      assert(choice->prefix(input + "z")["last"] == "b");
    }
    assert(rexc::compile("(?s:.)x.", backend)->test("\nxa"));
    assert(!rexc::compile("(?s:.)x.", backend)->test("ax\n"));
    assert(rexc::compile("(?m)^x$", backend)->search("a\nx\nb").view() == "x");
    assert(rexc::compile(R"(\f\v)", backend)->test("\f\v"));
    auto rep = rexc::compile("a{256}", backend);
    std::string a(256, 'a');
    assert(rep && rep->jit_status() == (backend == rexc::Backend::automatic
                                            ? rexc::JitStatus::unsupported
                                            : rexc::JitStatus::disabled));
    assert(rep && rep->test(a) && !rep->test(a + "a"));
    assert(rep->search("x" + a).view() == a);
    std::string longword(4096, 'x');
    longword += "b";
    auto lit = rexc::compile(longword, backend);
    assert(lit && lit->test(longword) &&
           lit->search("xx" + longword).view() == longword);
    std::string generated;
    for (int i = 0; i < 1024; ++i) generated += "a|";
    generated += "b";
    auto choices = rexc::compile(generated, backend);
    assert(choices && choices->search("..b").view() == "b");
    auto embedded = rexc::compile("(?<key>" + longword + ")=", backend);
    assert(embedded &&
           embedded->search(".." + longword + "=")["key"] == longword);
    auto huge = std::string(65536, 'z');
    assert(rexc::compile(huge, backend)->test(huge));
    auto quant = rexc::compile(longword + "+", backend);
    assert(quant && quant->prefix(longword + "bb!").view() == longword + "bb");
    auto big = rexc::compile("(?<a>a{256,300}?)(b+|c)", backend);
    assert(big && big->search("!" + a + "bb")["a"] == a);
    assert(big->match(a + "bb")[2] == "bb" && !big->test(a));
    assert(rexc::compile("^a{0,2000}b$")->test("b"));
    assert(rexc::compile("(a|b){350}")->match(std::string(350, 'a'))[1] == "a");
    assert(!rexc::compile("a{16384}"));
    auto crowded = rexc::compile("(a|b)*a(a|b){12}", backend);
    assert(crowded && crowded->test(std::string(13, 'a')));
    auto captures = rexc::compile("(a){300}(b)(c)(d)(e)(f)(g)(h)(i)", backend);
    assert(captures &&
           captures->search(std::string(300, 'a') + "bcdefghi", caps)[9] == "i");
  }
  assert(rexc::compile("a(").error().offset == 2);
  for (auto pattern :
       {"",         "a",     "(a|ab)b?",   "(a*)(a*)",  "(ab|a)+b",
        "(a|aa)*b", "^a|b$", "(a)?(b+)",   "[^a]{1,3}", "a{2,}b?",
        "(a.*b)|a", "^$",    "(a|b){0,3}", "a(b|a)*a$", "(?:ab)*a",
        "a?|b+",    "aba|a", "a|aba",      "b|abb",     "a|aa|aaa",
        "a[ab]*",   "[ab]ba"})
    compare(pattern);
  auto bytes = rexc::compile(R"([a-zA-Z0-9_]|\s)");
  for (int i = 0; i < 256; ++i) {
    char c = static_cast<char>(i);
    std::string_view s(&c, 1);
    assert(bytes->test(s) == rexc::regex<R"([a-zA-Z0-9_]|\s)">.test(s));
  }
}

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include <ranges>
#include <regex>
#include <rexc/bytes.hh>
#include <rexc/tuple.hh>
#include <string>
#include <string_view>

using namespace std::literals;
constexpr auto date =
    rexc::bytes::regex<R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))">;
constexpr auto input = "2026-12-14"sv;
static_assert(date(input));
static_assert(!rexc::bytes::regex<"a^">.test("a"));
static_assert(!rexc::bytes::regex<"a$">.prefix("aa"));
static_assert(rexc::bytes::regex<"a$">.search("ba").view() == "a");
static_assert(rexc::bytes::regex<"(.){2}">.match("ab").group<1>() == "b");
static_assert(!rexc::bytes::regex<"(x){0}">.match("")[1]);
static_assert(rexc::bytes::regex<"a{2,}">.search("abaa").view() == "aa");
static_assert(rexc::bytes::regex<"(a|b)+">.test("ab"));
static_assert(!rexc::bytes::regex<"(a|b)+">.test("ab!"));
static_assert(date.match(input).group<"year">() == "2026");
static_assert(date.match(input).group<2>() == "12");
static_assert(rexc::bytes::regex<"([ab]+)c">.search("xabc").group<1>() == "ab");
static_assert(std::ranges::input_range<decltype(date.find_all(""))>);
static_assert(std::predicate<decltype(date), std::string_view>);

static_assert(date.capture_count() == 3);
static_assert(date.match(input)["year"] == "2026");
static_assert(!date.match(input)["missing"]);
static_assert(!rexc::bytes::regex<"(?<x>a)?b">.match("b")["x"]);

void examples(const auto& re) {
  assert(re.capture_count() == 3);
  assert(re.match(input)["year"] == "2026");
  assert(!re.match(input)["unknown"]);
  assert(!re.match("bad")["year"]);
  assert(re.search("2026-12-14 2027-01-01", 1)["year"] == "2027");
  assert(!re.search(input, input.size() + 1));
  assert(re.test(input) && !re.test("2026-12-1"));
  assert(re.match(input).view() == input);
  assert(!re.match("2026-12-14!"));
  assert(re.prefix("2026-12-14!").view() == input);
  assert(!re.prefix("a2026-12-14"));
  assert(re.search("a2026-12-14!")[1] == "2026");
  auto text = "2026-12-14 2027-01-01"sv;
  int i = 0;
  for (auto m : re.find_all(text)) {
    assert(m.view().data() == text.data() + 11 * i);
    ++i;
  }
  assert(i == 2);
}

// Exhaust small binary strings against an independent implementation.
void compare(const char* pattern) {
  const std::regex expected(pattern);
  auto r = rexc::bytes::compile(pattern);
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

static_assert(rexc::bytes::regex<"a:a:|a:">.search("xa:a:").view() == "a:a:");
static_assert(rexc::bytes::regex<"a:|a:a:">.search("xa:a:").view() == "a:");
static_assert(rexc::bytes::regex<"b:|ab:c:">.search("xab:c:").view() == "ab:c:");
static_assert(rexc::bytes::regex<"(?:)*">.test(""));
static_assert(rexc::bytes::regex<"[0-9]X[0-9]">.search("1XX2X3").view() ==
              "2X3");
static_assert(
    rexc::bytes::regex<"[A-Z][a-z]*">.test("Abcdefghijklmnopqrstuvwxyz"));

void check_fast_paths() {
  constexpr auto id = rexc::bytes::regex<"[A-Za-z_][A-Za-z0-9_]*">;
  auto compiled = rexc::bytes::compile("[A-Za-z_][A-Za-z0-9_]*");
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
  auto ascii = rexc::bytes::compile("^[a-z]{2}[0-9]$");
  auto mix = rexc::bytes::compile("a[bxy]");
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
  auto words = rexc::bytes::compile("b:|ab:c:|d:");
  std::string_view input = "---ab:c:b:d:";
  auto first = words->search(input);
  assert(first.view() == "ab:c:" && first.view().data() == input.data() + 3);
  assert(std::ranges::distance(words->find_all(input)) == 3);
  auto fixed = rexc::bytes::compile("(.){2}(a){0}");
  assert(fixed->match("ab")[1] == "b" && !fixed->match("ab")[2]);
  assert(!rexc::bytes::compile("a^")->test("a"));
  assert(!rexc::bytes::compile("a$b")->test("ab"));
  assert(rexc::bytes::compile("(?:)*")->search("a"));
  assert(rexc::bytes::compile("[0-9]X[0-9]")->search("1XX2X3").view() == "2X3");
  assert(rexc::bytes::compile("a\\0|b\\0")->search("ab\0"sv).view() == "b\0"sv);
}

void check_literals() {
  constexpr auto words = rexc::bytes::regex<"abc|ab|XY|q">;
  auto runtime = rexc::bytes::compile("abc|ab|XY|q");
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
  assert(rexc::bytes::regex<R"(b|\xff)">.search(binary).view().data() ==
         binary.data() + 53);
  static_assert(rexc::bytes::regex<"(?i)[^a-z]+">.test("123"));
  static_assert(!rexc::bytes::regex<"(?i)[^a-z]+">.test("AB"));
  static_assert(rexc::bytes::regex<"[[:digit:]]+">.test("123"));
  static_assert(rexc::bytes::regex<"(a*)*">.prefix("x")[1] == "");
}

void check_byte_ranges() {
  using rexc::detail::Bits;
  Bits seed;
  seed.set(3);
  seed.set(193);
  for (int lo = 0; lo < 256; ++lo) {
    auto expected = seed;
    for (int hi = lo - 1; hi < 256; ++hi) {
      auto got = seed;
      got.range(lo, hi);
      if (hi >= lo) expected.set(hi);
      assert(got == expected);
    }
  }
}

int main() {
  static_assert(sizeof(rexc::Capture) == sizeof(std::string_view));
  constexpr rexc::Capture empty{std::string_view{}};
  static_assert(empty && empty->empty() && empty->data() != nullptr);
  static_assert(!rexc::Capture{} && rexc::Capture{}.length == 0);
  constexpr const char* null = nullptr;
  static_assert(!rexc::Capture{null});
  static_assert(!rexc::Capture{nullptr});
  static_assert(nullptr == rexc::Capture{} && empty != nullptr);
  static_assert(!rexc::Capture{nullptr, 0});
  static_assert(!rexc::Capture{nullptr, 3});
  static_assert(rexc::Capture{"", 0});
  static_assert(noexcept(empty.value()));
  static_assert(rexc::Capture{}.value().empty());
  static_assert(rexc::Capture{} != "" && empty == "");
  static_assert(rexc::Capture{} != "x" && empty != "x");
  static_assert(empty != rexc::Capture{});
  static_assert(rexc::Capture{"a"} == rexc::Capture{"a"});
  rexc::Capture converted = empty;
  assert(converted && converted.value().empty());
  converted.reset();
  assert(!converted && converted.value_or("fallback") == "fallback");
  assert(!converted.pointer && !converted.length);
  auto nullable = rexc::bytes::regex<"(a)?">.match(std::string_view{});
  assert(nullable && nullable[0] && nullable[0]->empty() && !nullable[1]);
  auto dynamic_nullable =
      rexc::bytes::compile("(a)?")->match(std::string_view{});
  assert(dynamic_nullable && dynamic_nullable[0] &&
         dynamic_nullable[0]->empty() && !dynamic_nullable[1]);
  // Exercise nested concatenations, empty branches and capture priority
  // with enough nodes to grow the shared parser stack several times.
  {
    std::string pattern, input;
    for (int i = 0; i < 64; ++i) {
      pattern += "(?:ab|c(?:d|)|)";
      input += i % 2 ? "ab" : "c";
    }
    auto re = rexc::bytes::compile(pattern + "(xy|x)(y|)");
    assert(re);
    input += "xy";
    auto found = re->match(input);
    assert(found && found[1] == "xy" && found[2] == "");
    assert(re->test("xy") && !re->test("zxy"));
  }
  check_byte_ranges();
  auto digits = rexc::bytes::compile(R"(\d+)", rexc::no_jit);
  assert(digits && !digits->test("abc123") && digits->contains("abc123"));
  assert(digits->test("123") && digits->contains("123"));
  static_assert(rexc::bytes::regex<"a*?">.prefix("aaa").view().empty());
  static_assert(rexc::bytes::regex<"a+?">.prefix("aaa").view() == "a");
  static_assert(rexc::bytes::regex<"a{2,4}?">.prefix("aaaa").view() == "aa");
  static_assert(rexc::bytes::regex<"a??b">.search("aabb").view() == "ab");
  static_assert(rexc::bytes::regex<"(a+?)(a*)">.match("aaa").group<2>() == "aa");
  static_assert(rexc::bytes::regex<"a.*?b">.search("xa1b2b").view() == "a1b");
  static_assert(rexc::bytes::regex<R"(\bword\b)">.test("word"));
  static_assert(!rexc::bytes::regex<R"(\b)">.test(""));
  static_assert(!rexc::bytes::regex<R"(\bword)">.search("sword", 1));
  static_assert(rexc::bytes::regex<"a(?i:b)c">.test("aBc"));
  static_assert(!rexc::bytes::regex<"a(?i:b)c">.test("aBC"));
  static_assert(rexc::bytes::regex<"a(?i)bC">.test("aBc"));
  static_assert(!rexc::bytes::regex<"a(?i)bC">.test("ABc"));
  static_assert(!rexc::bytes::regex<"(a(?i)b)c">.test("aBC"));
  for (bool native : {true, false}) {
    auto build = [native](std::string_view pattern) {
      return native ? rexc::bytes::compile(pattern)
                    : rexc::bytes::compile(pattern, rexc::no_jit);
    };
    auto chain = build(R"((?i)^([a-f]{2})(\w{30})$)");
    std::string tail(30, '_');
    auto subject = "fB" + tail;
    assert(chain && chain->test(subject));
    auto groups = chain->match(subject);
    assert(groups[1] == "fB" && groups[2] == tail);
    assert(!chain->test(subject + "x") && !chain->test(subject.substr(1)));
    for (size_t i = 0; i < subject.size(); ++i) {
      auto bad = subject;
      bad[i] = '!';
      assert(!chain->test(bad));
    }
    assert(!build(R"((?i)a^b)")->test("ab"));
    assert(!build(R"((?i)a$b)")->test("ab"));
    assert(build(R"((?i)^()$)")->test(""));
    auto lazy = build("(<.*?>)(.*?)$");
    assert(lazy && lazy->match("<a><b>")[1] == "<a>");
    assert(lazy->match("<a><b>")[2] == "<b>");
    assert(build("a+?")->match("aaa").view() == "aaa");
    assert(build("a{1,}?")->search("aaa").view() == "a");
    auto words = build(R"(\b(?i:word)\b)");
    assert(words && words->test("WORD") && !words->test("word_"));
    assert(!words->search("sword", 1));
    assert(words->search("word2 _word WoRd!").view() == "WoRd");
    assert(words->search("\xffword\0"sv).view() == "word");
    assert(std::ranges::distance(build(R"(\b)")->find_all("a b")) == 4);
    auto flags = build("x(?i:ab|cd)y(?i)z");
    assert(flags && flags->test("xCDyZ") && !flags->test("xCDYZ"));
    assert(build(R"([\b])")->test("\b"));
  }
  for (auto bad : {R"(\b+)", "a*??", "(?i:x", "(?i)*", "(?z:x)"})
    assert(!rexc::bytes::compile(bad));
  check_literals();
  check_fast_paths();
  auto [full, y, mo, d] = date.match(input);
  assert(y == "2026" && mo == "12" && d == "14" && full == input);
  auto re =
      rexc::bytes::compile(R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))");
  assert(re);
  std::cout << "native DFA " << (re->jit_status() == rexc::JitStatus::ready)
            << std::endl;
  examples(date);
  examples(*re);
  auto named = rexc::bytes::compile("(?<a>a)?(?<b>b*)")->match("");
  assert(named && !named["a"] && named["b"] == "" && !named["unknown"] &&
         !named[9]);
  assert(re->search(input)["year"] == "2026");
  auto many = rexc::bytes::compile("(a)(b)(c)(d)(e)(f)(g)(h)(?<last>i+)");
  rexc::bytes::Captures caps;
  assert(many->search("abcdefghii", caps)["last"] == "ii");
  assert(!many->search("x", caps));
  assert(many->search("abcdefghi")[9] == "i");
  assert(std::ranges::distance(rexc::bytes::regex<"">.find_all("abc")) == 4);
  assert(std::ranges::distance(rexc::bytes::regex<"^">.find_all("abc")) == 1);
  assert(std::ranges::distance(rexc::bytes::compile("a*")->find_all("baa")) ==
         3);
  assert(rexc::bytes::regex<"$">.search("a").view().empty());
  assert(rexc::bytes::regex<"a|ab">.match("ab").view() == "ab");
  assert(rexc::bytes::regex<"a|ab">.prefix("ab").view() == "a");
  assert(rexc::bytes::regex<"[a-z]+">.search("!abc!").view() == "abc");
  assert(rexc::bytes::regex<R"(\0.)">.test("\0\xff"sv));
  assert(rexc::bytes::regex<R"(\S+\s\D+\W)">.test("23 ab!"));
  assert(!rexc::bytes::regex<"(a|aa)*b">.search(std::string(100000, 'a')));
  for (auto bad : {"(", ")", "[z-a]", "[]", "a{3,1}", "(?<x>.)(?<x>.)", "\\",
                   "\\1", "a**", "(?=b)", "a{999999}", "a{2", "[a", "(?<>a)"}) {
    auto error = rexc::bytes::compile(bad);
    assert(!error && !error.error().detail.empty() &&
           error.error().offset <= std::string_view(bad).size());
  }
  for (bool native : {false, true}) {
    auto build = [native](std::string_view pattern) {
      return native ? rexc::bytes::compile(pattern)
                    : rexc::bytes::compile(pattern, rexc::no_jit);
    };
    for (unsigned count : {32, 33, 88, 128, 256, 257}) {
      std::string many;
      for (unsigned i = 1; i < count; ++i) many += "(a)";
      many += "(?P<last>b)";
      auto big = build(many);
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
      rexc::bytes::Captures scratch;
      assert(big->search(input, scratch)[count] == "b");
      auto choice = build("(?:" + many + "|z)+");
      assert(choice && !choice->match("z")["last"]);
      assert(choice->prefix(input + "z")["last"] == "b");
    }
    assert(build("(?s:.)x.")->test("\nxa"));
    assert(!build("(?s:.)x.")->test("ax\n"));
    assert(build("(?m)^x$")->search("a\nx\nb").view() == "x");
    assert(build(R"(\f\v)")->test("\f\v"));
    auto rep = build("a{256}");
    std::string a(256, 'a');
    assert(rep && rep->jit_status() == (native ? rexc::JitStatus::unsupported
                                               : rexc::JitStatus::disabled));
    assert(rep && rep->test(a) && !rep->test(a + "a"));
    assert(rep->search("x" + a).view() == a);
    std::string longword(4096, 'x');
    longword += "b";
    auto lit = build(longword);
    assert(lit && lit->test(longword) &&
           lit->search("xx" + longword).view() == longword);
    std::string generated;
    for (int i = 0; i < 1024; ++i) generated += "a|";
    generated += "b";
    auto choices = build(generated);
    assert(choices && choices->search("..b").view() == "b");
    auto embedded = build("(?<key>" + longword + ")=");
    assert(embedded &&
           embedded->search(".." + longword + "=")["key"] == longword);
    auto huge = std::string(65536, 'z');
    assert(build(huge)->test(huge));
    auto quant = build(longword + "+");
    assert(quant && quant->prefix(longword + "bb!").view() == longword + "bb");
    auto big = build("(?<a>a{256,300}?)(b+|c)");
    assert(big && big->search("!" + a + "bb")["a"] == a);
    assert(big->match(a + "bb")[2] == "bb" && !big->test(a));
    assert(rexc::bytes::compile("^a{0,2000}b$")->test("b"));
    assert(rexc::bytes::compile("(a|b){350}")->match(std::string(350, 'a'))[1] ==
           "a");
    assert(!rexc::bytes::compile("a{16384}"));
    auto crowded = build("(a|b)*a(a|b){12}");
    assert(crowded && crowded->test(std::string(13, 'a')));
    auto captures = build("(a){300}(b)(c)(d)(e)(f)(g)(h)(i)");
    assert(captures &&
           captures->search(std::string(300, 'a') + "bcdefghi", caps)[9] == "i");
  }
  assert(rexc::bytes::compile("a(").error().offset == 2);
  for (auto pattern :
       {"",         "a",     "(a|ab)b?",   "(a*)(a*)",  "(ab|a)+b",
        "(a|aa)*b", "^a|b$", "(a)?(b+)",   "[^a]{1,3}", "a{2,}b?",
        "(a.*b)|a", "^$",    "(a|b){0,3}", "a(b|a)*a$", "(?:ab)*a",
        "a?|b+",    "aba|a", "a|aba",      "b|abb",     "a|aa|aaa",
        "a[ab]*",   "[ab]ba"})
    compare(pattern);
  auto bytes = rexc::bytes::compile(R"([a-zA-Z0-9_]|\s)");
  for (int i = 0; i < 256; ++i) {
    char c = static_cast<char>(i);
    std::string_view s(&c, 1);
    assert(bytes->test(s) == rexc::bytes::regex<R"([a-zA-Z0-9_]|\s)">.test(s));
  }
}

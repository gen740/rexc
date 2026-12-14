#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <random>
#include <rexc/rexc.hh>

using namespace std::literals;
using namespace rexc::detail;
static_assert(rexc::regex<"[ab]*a[ab]{16}">.test("abbbbbbbbbbbbbbbb"));
static_assert(!rexc::regex<"[ab]*a[ab]{16}">.test("bbbbbbbbbbbbbbbbb"));
static_assert(rexc::regex<".*a.{15}b">.search("!\naxxxxxxxxxxxxxxxb").view() ==
              "axxxxxxxxxxxxxxxb");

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

// Verify every returned position, including the absence of a final hit.
template <rexc::Literal Pattern>
void compare_range(const std::string& text) {
  auto re = rexc::compile(Pattern.view());
  assert(re);
  auto p = Compiler{Pattern.view()}.build();
  std::vector<size_t> scratch(4 * p.code.size() * p.names.size());
  size_t start = 0;
  auto expected = [&] {
    Capture out[33]{};
    execute(p, text, Mode::search, start, scratch.data(), out);
    return out[0];
  };
  for (auto m : re->find_all(text)) {
    auto v = expected();
    assert(v && !v->empty() && m[0] == v && m.view().data() == v->data());
    start = size_t(v->data() - text.data()) + v->size();
  }
  assert(!expected());
  start = 0;
  for (auto m : rexc::regex<Pattern>.find_all(text)) {
    auto v = expected();
    assert(v && m.view() == *v && m.view().data() == v->data());
    start = size_t(v->data() - text.data()) + v->size();
  }
  assert(!expected());
}

int main() {
  for (size_t n : {15, 16, 17, 31, 32, 33, 95, 96, 127, 128, 129, 1024}) {
    std::string run(n, 'b');
    compare_range<"[ab]*a[ab]{6}(?:z|y)">(run + "z" + run + "abbbbbby!aaaaaaaz");
    compare_range<"[ab]*a[ab]{6}(?:z|y)">(run + "abbbbbb!" + run + "abbbbbbx");
    // A repeated first byte selects the final-byte probe. Exercise a
    // false candidate, a hit at the last possible offset and a miss.
    compare_range<"bbbbbbbbbbbbbbba">(run + "!a" + run + "bbbbbbbbbbbbbbba");
    compare_range<"bbbbbbbbbbbbbbba">(run + "!a");
    compare_range<"ABCDEFGHIJKLMNOPQRSTUVWXYZ">(
        run + "ABCDEFGHIJKLMNOPQR!TUVWXYZ" + run + "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
  }
  for (size_t lane = 0; lane <= 128; ++lane) {
    auto pad = std::string(lane, '.');
    auto text = pad + "TheTheThzHolmesHo!mes Holmes\tHolmes  abc xx Holmes xx " +
                pad + "TheHolmes";
    compare_range<"[a-zA-Z]+ing">(pad + "ing ingingthing!wing winging" + pad +
                                  "aing");
    compare_range<"[ab]+aba">(pad + "abababa!bababa" + pad + "aaba");
    compare_range<"a+aaa">(pad + "aaaaa!aaaaaaaaa" + pad + "aaaa");
    auto dense =
        std::string(lane, 'a') + "aexaeiaei" + std::string(160, 'a') + "aei";
    compare_range<"aei">(dense);
    compare_range<"aaa">(dense);
    compare_range<"Twi">(pad + "TwiTwiTwxTwjTwi" + pad);
    compare_range<"The">(text);
    compare_range<"Holmes">(text);
    compare_range<R"(\w+\s+Holmes)">(text);
    compare_range<R"(\w+\s+Holmes\s+\w+)">(text);
    compare_range<"a+b+ababa">(pad + "aababababaabbababa" + pad);
    compare_range<"a+b+aba[b]+[a]+">(pad + "aabbabaabbababbbaa" + pad);
    compare_range<"a+b+aba[b]+[c]+">(pad + "aabbababbcc" + pad);
  }
  for (size_t n = 0; n <= 80; ++n) {
    auto input = std::string(n, 'x');
    if (n) input.back() = 'y';
    auto sparse = std::string(80, '.') + "z--" + std::string(512 + n, '.');
    compare_range<"zqj">(sparse + "zqj");
    compare_range<"zqj">(sparse + std::string(300, 'z') + "zqj");
    compare_range<"zqj">(sparse + "z--z--z--z--z--z");
    compare_range<"[abcdw]">(std::string(128 + n, 'x') + "wabc");
    auto runs = input + " !xyz--ab\xff\x80_000"s + std::string(n, 'z') + "z..";
    compare_range<R"(\w+)">(runs);
    compare_range<"[a-z]+">(runs);
    compare_range<"[a-z]{2,}">(runs);
    compare_range<R"([a-z\xff]+)">(runs);
    compare_range<R"([\xe0\xe2\xff])">(std::string(n, 'a') + "\xff\xe2"s);
    compare_range<".y">(input + "\nyxyy");
    compare_range<"[^a]x">(input + "axbx");
    compare_range<R"(\w+://[^/\s?#]+[^\s?#]+(?:\?[^\s#]*)?(?:#[^\s]*)?)">(
        input+" http:/x://y https://a.b/c?d#e "+input+"://bc");
    compare_range<"y">(input);
    compare_range<"x">(input);
    compare_range<"xy">(input);
    auto long_word = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"s;
    auto tail = input + long_word;
    compare_range<"ABCDEFGHIJKLMNOPQRSTUVWXYZ">(tail);
    compare_range<"ABCDEFGHIJKLMNOP">(tail);
    compare_range<"ABCDEFGHIJKLMNOPQRSTUVWXYZ123456">(tail + "123456");
    compare_range<"ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567">(tail + "1234567");
    compare_range<"ABCDEFGHIJKLMNOPQRSTUVWXYZ">(std::string(192, 'Z') + tail);
    auto digits = std::string(n, '4') + ".123 x5.6789..7.8 00.12 9/2";
    compare_range<R"((?:[0-4][0-9]|[5-9])\.[0-9]+)">(digits);
    compare_range<R"((?:[01]?[0-9][0-9]?\.){2}[0-9]+)">(digits);
    compare_range<R"((?:[0-4][0-9]\.|[5-9]/)[0-9]+)">(digits);
    compare_range<R"((?:[0-4][0-9]|[5-9])\.?[0-9]+)">(digits);
    compare_range<R"((?:[0-4][0-9]+|[5-9])\.[0-9]+)">(digits);
  }
  static_assert(rexc::regex<"abcd|ab|bc">.search("xabcd").view() == "abcd");
  for (size_t lane = 0; lane <= 65; ++lane) {
    std::string pad(lane + 1, '.');
    std::string tail(65 - lane, '!');
    compare<"abcd|ab|bc|cd">(pad + "abcd" + tail, 1);
    compare<"ab|abcd|bc|cd">(pad + "abcd" + tail, 1);
    compare<"abcd|abce|bc|de|ef|fg|gh|hi">(pad + "abxhi" + tail, 1);
    compare<"abx|aby|zz|xy">(pad + "abzaby" + tail, 1);
    compare<"ab[a-z]+|xy[a-z]+|cd[a-z]+">(pad + "ab!xyzz!" + tail, 1);
    compare<R"(\xff\0|\0a|bc)">(pad + "\xff\0"s + tail, 1);
    compare<"ab|cd|ef">(pad + "ef", 1);
    compare<"ab|cd|ef">(pad + "e", 1);
    compare<"ab|cd|ef|gh|ij|kl|mn|op|qr">(pad + "qr" + tail, 1);
    compare<"a|cd|ef">(pad + "ef" + tail, 1);
    auto prose =
        std::string(lane + 64, 'x') + "FoFxTo!Tom" + std::string(70, '!');
    compare<"Tom|Sawyer|Huckleberry|Finn">(prose, 1);
    compare<"Foo|Fo|Top|Tom">(prose, 1);
    compare<"Tom|Sawyer|Huckleberry|Finn">(pad + "Toms" + tail, 1);
    compare<"AX|BC|DD|PQ">(pad + "PQ" + tail, 1);
    compare<"Street|Sherlock">(pad + "SSherlock" + tail, 1);
  }
  constexpr auto mail = rexc::regex<R"([\w\.+-]+@[\w\.-]+\.[\w\.-]+)">;
  static_assert(mail.search("a@.a b@...@aa.a").view() == "b@...");
  for (auto s : {"", "@", "a@.", "a@..", "a@...", "x@y.z.", "a@.yz", "x@yz.",
                 "a@no@a.b", "a@b..c@z.z", "a+b@..- x@y.z", "a@.b@x.y!"}) {
    for (size_t k = 0; k <= View(s).size() + 1; ++k) {
      compare<R"([\w\.+-]+@[\w\.-]+\.[\w\.-]+)">(s, k);
      compare<R"([a@]+@[a.]+\.[a.]+)">(s, k);
      compare<R"([a]+@[a.@]+\.[a.@]+)">(s, k);
    }
  }
  std::mt19937 mail_rng(714);
  for (int n = 0; n < 512; ++n) {
    std::string s(80, ' ');
    for (auto& c : s) c = "a.@-+_7!@.\0\xff"[mail_rng() % 12];
    compare<R"([\w\.+-]+@[\w\.-]+\.[\w\.-]+)">(s, mail_rng() % 81);
  }
  for (size_t n = 0; n < 192; ++n) {
    std::string s(260, 'a');
    for (size_t i = 0; i + 3 < s.size(); i += 3) s[i + 2] = 'i';
    s.replace(n, 3, "aei");
    compare<"aei">(s, 1);
    compare<"a.i">(s, 1);
    compare<"[ab]aei">(s, 0);
    compare<"aei">(s.substr(0, n + 3), 0);
    compare<"zqj">(s + "zqj", 1);
  }
  // Reuse of a capture-free match must preserve positions, lifetime and
  // indexing.
  for (size_t n = 0; n <= 96; ++n) {
    std::string s(n, 'x');
    s += "\xff\0wcabc"s;
    for (auto offset : {size_t(0), n, n + 1, s.size(), s.size() + 1}) {
      compare<"w">(s, offset);
      compare<"[ac]">(s, offset);
      compare<"[abcdw]">(s, offset);
      compare<R"([\xff\0w])">(s, offset);
      compare<"abc">(s, offset);
      compare<"^abc">(s, offset);
      compare<"abc$">(s, offset);
      compare<"(abc)">(s, offset);
    }
  }
  for (auto pattern :
       {"abc", "a", "[ac]", "[abcdw]", "[a-c]", "a{1}bc", "(?:abc)"}) {
    auto re = rexc::compile(pattern);
    assert(re);
    auto s = "abcxxabc"sv;
    auto p = Compiler{pattern}.build();
    std::vector<size_t> scratch(4 * p.code.size() * p.names.size());
    size_t start = 0;
    Capture expected[33]{};
    for (auto m : re->find_all(s)) {
      expected[0].reset();
      execute(p, s, Mode::search, start, scratch.data(), expected);
      assert(m[0] == expected[0] && !m[1] && !m["missing"]);
      assert(m.view().data() == expected[0]->data());
      start = size_t(m.view().data() - s.data()) + m.view().size();
    }
    expected[0].reset();
    execute(p, s, Mode::search, start, scratch.data(), expected);
    assert(!expected[0]);
  }
  for (size_t i=0; i<256; ++i) {
    auto s=std::string(5,char(i))+" ..abc";
    compare<R"(\w+)">(s,0);
    compare<R"([^A-Z]{2,})">(s,1);
    compare<R"([\x80-\xff]*)">(s,0);
  }
  for (auto pattern : {R"(\w+)", R"([ab]{2,})", R"(^.bc(d|e))"}) {
    auto re = rexc::compile(pattern);
    assert(re);
    auto s="abcd abcde"sv;
    auto p=Compiler{pattern}.build();
    std::vector<size_t> scratch(4*p.code.size()*p.names.size());
    size_t start=0;
    for(auto m:re->find_all(s)){
      Capture expected[33]{};
      execute(p, s, Mode::search, start, scratch.data(), expected);
      assert(m[0] == expected[0] && m[1] == expected[1]);
      start = size_t(m.view().data() - s.data()) + m.view().size();
    }
    assert(!re->search_from(s, start));
  }
  for (auto s :
       {""sv, "z"sv, "zbc"sv, "zbce"sv, "abcd"sv, "xzbcde"sv, "\xff\0e"sv}) {
    for (size_t start = 0; start <= s.size() + 1; ++start) {
      compare<"^zbc(d|e)">(std::string(s), start);
      compare<"^.bc(d|e)">(std::string(s), start);
      compare<"^z{0}abc">(std::string(s), start);
      compare<"^[a-z]bcd">(std::string(s), start);
      compare<R"(^\xff\0(e|z))">(std::string(s), start);
    }
    auto range = rexc::compile("^zbc(d|e)")->find_all(s);
    auto expected = s.starts_with("zbcd") || s.starts_with("zbce");
    assert((range.begin() != range.end()) == expected);
    for (auto m : range) assert(m[1] == s.substr(3, 1));
  }
  static_assert([] {
    size_t hits = 0;
    for (auto m : rexc::regex<"^a">.find_all("aa")) hits += m.view().size();
    return hits == 1;
  }());
  for (auto pattern :
       {"aaa", "aba", "aqj", "aqa", "The", "Twi", "a{3}", R"(\xff\0a)"}) {
    auto re = rexc::compile(pattern);
    auto p = Compiler{pattern}.build();
    std::vector<size_t> scratch(4 * p.code.size() * p.names.size());
    assert(re);
    for (size_t lane = 0; lane < 66; ++lane) {
      std::string s(lane, '.');
      for (int i = 0; i < 5; ++i) s += "aaaabaabaTwiTheaqjaqa\xff\0a"s;
      size_t start = 0;
      for (auto m : re->find_all(s)) {
        Capture expected[33]{};
        execute(p, s, Mode::search, start, scratch.data(), expected);
        assert(expected[0] && m.view() == expected[0] &&
               m.view().data() == expected[0]->data());
        start = size_t(m.view().data() - s.data()) + m.view().size();
      }
      Capture expected[33]{};
      execute(p, s, Mode::search, start, scratch.data(), expected);
      assert(!expected[0]);
    }
  }
  for (size_t lane = 0; lane < 67; ++lane) {
    auto s = std::string(lane, 'a') + "Tw!tWAiNtWain" + std::string(66, 'x');
    compare<"(?i)Twain">(s, 0);
    compare<"Twain">(s, 1);
    compare<"(?i)the">(s + "tHE", lane);
    compare<"T[a-z]ain">(s, 0);
    compare<"aqa">(s + "aqa", 0);
    compare<"aqj">(s + "aqj", lane);
  }
  for (size_t n = 0; n <= 130; ++n) {
    auto pad = std::string(n, '.');
    auto tail = std::string(140 - n, '!');
    compare<"Sherlock|Holmes">(pad + "Sh!Ho?HolmesSherlock" + tail, 1);
    compare<"Sher[a-z]+|Hol[a-z]+">(pad + "Sher!HolmesSherlock" + tail, 0);
    compare<R"(\xff\0a|\0\xffb)">(pad +
                                      "\xff\0\xff"
                                      "b"s +
                                      tail,
                                  0);
    compare<"ab|ac">(pad + "ac" + tail, 0);
    compare<"ab|c">(pad + "c" + tail, 0);
    compare<"ab|cd">(pad + "cd", 0);
    compare<R"(Sherlock\s+Holmes)">(
        pad + "Sherlock Holmes!Sherlock\t \nHolmes" + tail, 1);
    compare<"ab[0-9]+cd">(pad + "ab0cfab123cd" + tail, 1);
    compare<"ab[b]+cd">(pad + "abbbbcd" + tail, 0);
    compare<"ab[c]+cd">(pad + "abccccd" + tail, 0);
  }
  for (size_t n = 0; n <= 100; ++n) {
    auto pad = std::string(n, '!');
    auto tail = std::string(100 - n, '!');
    auto noisy = pad + "ERROR-12x4ERROR-1234" + tail;
    compare<"ERROR-[0-9]{4}">(noisy, 1);
    compare<"ERROR-[0-9]{4}">(pad + "ERROR-1234", 0);
    compare<"E[0-9]{2}">(pad + "E77" + tail, 0);
    compare<"E[0-9]{9}">(pad + "E123456789" + tail, 0);
    compare<R"([xy]AB[\x80-\xff]{3}!)">(pad + "xAB\xff\x80\x91!" + tail, 0);
    compare<"a[0-9][1-9]{3}x">(pad + "a0123x" + tail, 1);
    compare<"[a-z]shing">(pad + "assxngfishing" + tail, 1);
    compare<"a...b">(pad + "aZZZb" + tail, 1);
    auto s = pad + "thethethethe" + tail + "the";
    size_t hits = 0;
    for (auto m : rexc::regex<"the">.find_all(s)) {
      assert(m.view() == "the");
      ++hits;
    }
    assert(hits == 5);
  }
  auto saved = rexc::compile("abc")->search("abc");
  assert(saved && saved[0] == "abc" && !saved[1] && !saved["name"]);
  for (auto pattern : {"a*", "(a*)", "a?", "a|", "[ab]*"}) {
    auto re = rexc::compile(pattern);
    assert(re);
    size_t hits = 0;
    for (auto m : re->find_all("a")) {
      assert(m.view() == (hits == 0 ? "a" : ""));
      ++hits;
    }
    assert(hits == 2);
  }
  // Compare offsets and every capture with the unfiltered ordered runner.
  static_assert(rexc::regex<"^.bc(d|e)">.search("xbcdZ").group<1>() == "d");
  static_assert(!rexc::regex<"^zbc(d|e)">.search_from("zbcd", 1));
  static_assert(
      rexc::regex<"((?:ABCA|ACBA)([01]{2}))">.search("ABBA10ACBA01").group<2>() ==
      "01");
  static_assert(rexc::regex<".*.*=.*">.search("x\na=b\nc").view() == "a=b");
  static_assert(rexc::regex<R"([a-z]+://[a-z]+[a-z/]+(?:\?[0-9]*)?)">.search("x://q x://a/?12!").view()=="x://a/?12");
  for (auto text : {"", "abc", "zbce!", "zbcf", "zbcde", "Xabcde",
                    "x\na=b=c\nzz", "==\nx", "x://q x://a/?12!", "x://zz?#z",
                    "aa://zz//?#", "ba://a/c?12#qq", "x://zz//zz://a/"}) {
    for (size_t start = 0; start <= View(text).size() + 1; ++start) {
      compare<"^zbc(d|e)">(text, start);
      compare<"^.bc(d|e)">(text, start);
      compare<"a(b|(c))">(text, start);
      compare<"a(b|cd)">(text, start);
      compare<"a(b|c){2}">(text, start);
      compare<".*.*=.*">(text, start);
      compare<"[abc]*b[abc]*">(text, start);
      compare<R"([a-z]+://[a-z]+[a-z/]+(?:\?[0-9]*)?(?:#[a-z]*)?)">(text, start);
      compare<"a+:b+c+">(text, start);
    }
  }
  for (size_t n = 0; n < 96; ++n) {
    std::string s(n, '!');
    s += "axxaACCA11ABCA10aBcAbC";
    compare<"((?:ABCA|ACBA)([01]{2}))">(s, n / 2);
    compare<"(?i)abc">(s, n / 2);
    compare<"(?i)[A-Z]a.c">(s, 0);
    compare<"(?i)(abc)">(s, 0);
    compare<"(?i)aa">(std::string(n, 'a') + "AA", n / 2);
    std::string sparse(600 + n, 'x');
    sparse += "42z55b";
    compare<"(?:[0-4]a|[5-9]b)">(sparse, 0);
    compare<"(?:[0-4]+|[5-9]+)b">(sparse, 7);
    compare<"(?:[0-4]a|[6-9]b)">(sparse, 15);
    compare<"(?:[0-4]a|[5-9]b)?">(sparse, 0);
  }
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

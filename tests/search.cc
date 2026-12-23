#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <random>
#include <rexc/bytes.hh>
#include <string>
#include <string_view>
#include <vector>

#include "../bench/rebar/lines.hh"

using namespace std::literals;
using namespace rexc::detail;
static_assert(rexc::bytes::regex<"[ab]*a[ab]{16}">.test("abbbbbbbbbbbbbbbb"));
static_assert(!rexc::bytes::regex<"[ab]*a[ab]{16}">.test("bbbbbbbbbbbbbbbbb"));
static_assert(
    rexc::bytes::regex<".*a.{15}b">.search("!\naxxxxxxxxxxxxxxxb").view() ==
    "axxxxxxxxxxxxxxxb");

static_assert(
    rexc::bytes::regex<"Sher[a-z]+|Hol[a-z]+">.search("Sher!Holmes").view() ==
    "Holmes");
static_assert(rexc::bytes::regex<"[ab]+aba">.search("xabababa").view() ==
              "abababa");
static_assert(rexc::bytes::regex<" [ab]{0,3}ab ">.search(" aaaab ").view() ==
              " aaaab ");
static_assert(!rexc::bytes::regex<" [ab]{0,3}ab ">.search(" aaaaab "));

template <rexc::Literal Pattern>
void compare(const std::string& text, size_t start) {
  constexpr auto fixed = rexc::bytes::regex<Pattern>;
  auto re = rexc::bytes::compile(Pattern.view());
  assert(re);
  auto p = Compiler{Pattern.view()}.build();
  std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
  Capture expected[Names::compact]{};
  execute(p, text, Mode::search, start, scratch.data(), expected);
  auto check = [&](auto match) {
    for (size_t i = 0; i < p.names.size(); ++i) {
      auto v = match[i];
      assert(v == expected[i]);
      if (v) assert(v->data() == expected[i]->data());
    }
  };
  check(fixed.search(text, start));
  check(re->search(text, start));
}

// Verify every returned position, including the absence of a final hit.
template <rexc::Literal Pattern>
void compare_range(const std::string& text) {
  auto re = rexc::bytes::compile(Pattern.view());
  assert(re);
  auto p = Compiler{Pattern.view()}.build();
  std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
  size_t start = 0;
  auto expected = [&] {
    Capture out[Names::compact]{};
    execute(p, text, Mode::search, start, scratch.data(), out);
    return out[0];
  };
  size_t hits = 0;
  for (auto m : re->find_all(text)) {
    ++hits;
    auto v = expected();
    assert(v && !v->empty() && m[0] == v && m.view().data() == v->data());
    start = size_t(v->data() - text.data()) + v->size();
  }
  assert(!expected());
  assert(re->find_all(text).count() == hits);
  assert(rexc::bytes::regex<Pattern>.find_all(text).count() == hits);
  start = 0;
  for (auto m : rexc::bytes::regex<Pattern>.find_all(text)) {
    auto v = expected();
    assert(v && m.view() == *v && m.view().data() == v->data());
    start = size_t(v->data() - text.data()) + v->size();
  }
  assert(!expected());
}

// Compare accelerated searches with the unfiltered ordered closure.
// Check offsets explicitly because equal text can occur at multiple starts.
void search_plans() {
  // A leading lazy star can enter a greedy split after its first byte.
  // The capture must cover all four a's, even with another valid split.
  compare<R"(((?i:a)+[^b]\d*|(?:a|ab){1,3}(?i:a){0})*?b{1,3})">("aaaababb!123",
                                                                0);
  for (size_t start = 0; start <= 5; ++start)
    compare<"(a+a)*?b">("aaaab", start);
  for (size_t n : {0, 1, 31, 127, 2047, 2048, 2051}) {
    auto text = std::string(n, '!') + "zabbbab";
    compare_range<"(?:[a-z]ab)?b">(text);
    compare_range<"a(b)|a">(text);
  }
  // The compact compiler retains independent optional splits and provides
  // an oracle for the dynamic shared-exit lowering of wide greedy bounds.
  for (View pattern : {"[ab]{1,3}",
                       "[ab]{4,12}",
                       "a{64}",
                       "(a){0,35}ab",
                       "(a|b){1,34}b",
                       "[ab]{0,40}a",
                       "([ab]{0,33})([ab]{0,34})a",
                       "(a?){0,34}a",
                       "(a){1,34}?ab",
                       "(?:a-?){0,34}a!",
                       "((?:ab|a)+){2,9}?b",
                       "(?:(a*)*?){8}b",
                       "(?:(a|aa)?){0,10}a!",
                       "(?:()){8,9}a",
                       "(?:a{0}){8,9}a",
                       "(?:(a+)()){8}a!",
                       "(?:aa|a){7,8}b",
                       "(?:(a+?){2}){8}a!",
                       "(?:a(?:b|a?)){2,8}b",
                       "(?:[ab]ab)?b",
                       "a|a(b)",
                       "a(b)|a",
                       "aa(a+)|ab(b+)",
                       "(a)|ab(a+)",
                       "(aab)|(a)|(b)",
                       "(a+a)*?b",
                       "(a+[^b]|a)*?b{1,3}"}) {
    Compiler reference{pattern};
    reference.parse();
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    std::vector<size_t> scratch;
    for (size_t n = 0; n < 70; ++n) {
      auto text = std::string(n, 'a') + (n % 2 ? "ab" : "a!");
      for (auto mode : {Mode::full, Mode::prefix, Mode::search}) {
        Capture expected[inline_slots]{};
        size_t start = mode == Mode::search ? n / 4 : 0;
        LargePlan::threads(reference.p, text, mode, start, expected, scratch,
                           LargePlan::Bytes{reference.p});
        auto m = mode == Mode::full     ? re->match(text)
                 : mode == Mode::prefix ? re->prefix(text)
                                        : re->search(text, start);
        for (size_t i = 0; i < reference.p.names.size(); ++i) {
          assert(m[i] == expected[i]);
          if (expected[i]) assert(m[i]->data() == expected[i]->data());
        }
      }
    }
  }
  std::mt19937 generator(404);
  for (auto pat : {R"((?s)^((.*)()()($)))", R"((?s)^(..)(.*?)(.)$)",
                   R"((?s)^(.(.*).)()$)", R"((?s)^(.*)()$(x){0})",
                   R"((?s)^(.+?)()$)", R"((?s)^(a*)(.*)$)", R"(^(.*)()$)"}) {
    auto re = rexc::bytes::compile(pat);
    assert(re);
    Compiler c{pat, true};
    c.parse();
    std::vector<size_t> scratch;
    for (View text : {""sv, "a"sv, "abc"sv, "a\nbc"sv, "a\0bc"sv}) {
      Capture expected[inline_slots]{};
      LargePlan::threads(c.p, text, Mode::search, 0, expected, scratch,
                         LargePlan::Bytes{c.p});
      auto m = re->search(text);
      for (size_t i = 0; i < c.p.names.size(); ++i) {
        assert(m[i] == expected[i]);
        if (expected[i]) assert(m[i]->data() == expected[i]->data());
      }
      assert(!re->search(text, 1));
    }
  }
  auto long_branch = std::string(270, 'c');
  for (
      const std::string& pattern : std::vector<std::string>{
          R"(([a-z]abb|[a-z]baa)\s)",
          R"(ab(\w+)|ac(\w+))",
          R"((ab|abc))",
          R"(()(abb|baa))",
          R"((aa|ab)$)",
          R"((?m)^ab|ab$)",
          R"((?:abb|aab)(a*))",
          R"((ab)(?:xy|bc))",
          R"((abb|aba|ba[ab]|aa).)",
          R"((ab|abb|abc|aa|abca))",
          R"(\w$)",
          R"([ab]*aa$)",
          R"([ab]*ab[abc]*)",
          R"(\b\w+ab\b)",
          R"(\b\w+\s+ab\s+\w+\b)",
          R"(.{0,3}(a|ab|aba|bc))",
          R"([ab]{1,4}(ba|a|b))",
          R"([ab]{1,4}?(ba|a|b))",
          R"([ab]{0,4}(a|aa)z)",
          R"((a*)bc)",
          R"((a|b)*ab)",
          R"(^(?:a|b{1,3})$)",
          R"((?m)^a(b?)$)",
          R"((?m:a$)|b$)",
          R"((?s:.){1,3}(aa|b))",
          R"((a+)|(ab)|(b+?)|(bc)|(c+)|(cc)|(d)|(e)|(\babc\b)|(\s+))",
          R"((ab+c)|(b{2,5})|(aa)|(b)|(c)|(a)|(z)|(x)|(y))",
          R"(\b(a)\b|\b(b)\b|\b(c)\b|\b(aa)\b|\b(ab)\b|\b(abc)\b|\b(x)\b|\b(y)\b|\b(z)\b)",
          R"(\b(a(?:ba|b)|[bc])\b)",
          R"((?i)ab[a-z]+|ca[a-z]+|bc[a-z]+)",
          R"(ab.{1,4}ba|ba.{1,4}ab)",
          R"([ab]{2}\s[bc]{3})",
          R"(abc([ab]+)c|abc(c+))",
          R"(^([ab]+) (c*)(?: (a+))?$)",
          R"(^((a)|(b))+(c)?$)",
          R"(^((a|b)*)(c*)$)",
          R"(^([a-z]+)(b+)$)",
          R"(^([a-z]*)(a*?)$)",
          R"(^((a?)b)*$)",
          R"(^([ab]*)(c*)$)",
          R"(^[ab].*a*$)",
          R"((?m)^.*$)",
          R"([abc]*[ac]|[ab])",
          R"([ab]*c|a)",
          R"([a-z]*[^a]|[ab])",
          R"(\b\w{2,}\b)",
          R"((ab+)@([ac]+)|(bc+):([a-z]+))",
          "ab|bc|ca|aa|ba|ac|cc|cb|bb|BA|zz|xy|" + long_branch,
          "abc|ab|b|a|" + long_branch,
          "ab|abc|(?:abc)|" + long_branch,
          "((a)b|a(b)|" + long_branch + ")",
          "(?:\\b(a)|b(c)|" + long_branch + ")"}) {
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    Compiler parser{pattern, true};
    parser.parse();
    auto& p = parser.p;
    std::vector<size_t> scratch;
    for (int trial = 0; trial < 120; ++trial) {
      std::string text;
      for (int j = trial % 53; j > 0; --j)
        text += "aaabbc \t\n!"[generator() % 10];
      if (trial % 5 == 0) text += " a ab b abc aab";
      if (trial == 2) text = std::string(2047, '!') + "abc abc";
      if (trial == 1) text = long_branch + "ab";
      auto check = [&](auto result, Mode mode, size_t start) {
        std::vector<Capture> expected(p.names.size());
        LargePlan::threads(p, text, mode, start, expected.data(), scratch,
                           LargePlan::Bytes{p});
        for (size_t i = 0; i < p.names.size(); ++i) {
          assert(result[i] == expected[i]);
          if (expected[i]) assert(result[i]->data() == expected[i]->data());
        }
      };
      size_t start = generator() % (text.size() + 1);
      check(re->search(text, start), Mode::search, start);
      check(re->match(text), Mode::full, 0);
      check(re->prefix(text), Mode::prefix, 0);
      if (p.names.size() > 9) {
        size_t from = 0;
        for (auto hit : re->find_all(text)) {
          check(hit, Mode::search, from);
          assert(!hit.view().empty());
          from = size_t(hit.view().data() - text.data()) + hit.view().size();
        }
        check(rexc::bytes::Match{}, Mode::search, from);
      }
    }
  }
}

// Compare spans and all participating tags with the unfiltered ordered
// closure, including repeated text where a wrong start can look identical.
void interval_search() {
  std::mt19937 rng(712);
  auto pair = rexc::bytes::compile("[ac]");
  for (size_t n = 0; n <= 130; ++n) {
    std::string text(n, 'b');
    std::vector<size_t> want, got;
    for (size_t i = 0; i < n; ++i)
      if (i % 3) {
        text[i] = i % 2 ? 'a' : 'c';
        want.push_back(i);
      }
    for (const auto& result : pair->find_all(text)) {
      auto v = result.view();
      assert(v.size() == 1);
      got.push_back(size_t(v.data() - text.data()));
    }
    assert(want == got);
  }
  for (bool native : {true, false}) {
    auto anchored = native ? rexc::bytes::compile("^.bc(d|e)")
                           : rexc::bytes::compile("^.bc(d|e)", rexc::no_jit);
    for (View s :
         {"abc"sv, "abbc"sv, "xabce"sv, "abce"sv, "abcde"sv, "abcdabcd"sv}) {
      auto match = anchored->search(s);
      int hits = 0;
      for (const auto& result : anchored->find_all(s)) {
        auto v = result.view();
        assert(v.data() == s.data() && v == match.view());
        ++hits;
      }
      assert(hits == int(bool(match)));
    }
  }
  std::string pad(270, 'q');
  for (std::string pat : std::vector<std::string>{
           R"(^([a-z]+)(?:\t(.+))?$)",
           R"(^(\S{8})(\S)\b)",
           R"(\b\w{12,}\b)",
           R"(([ab]+)@([a-z]+))",
           "(?:a+){100}|",
           "(?:a|ab)|",
           "([A-Z]ab|[A-Z]ba)[ab]",
           "a[b! ]|bb",
           "ab|ba",
           "[ab]aaab|baa[ab]a",
           "abbaa|baaaa",
           "(?:ab+ *){2,5}",
           "(?:ab+ *){1,90}",
           "(?:ab+[ab]*){1,5}",
           "a[^b]*b|b",
           "[!ab]aaa|abb[a!]",
           "([ab]){1,4}",
           "[ab]{32,64}",
           "[a-z]{4,8}",
           "((?:aab|aba|abb)([ab]{2}))",
           "^ *((a|ab)+?) +(b+)",
           R"(\b(?:(\w{6})|(\w{5}))\b)",
           R"(^ *(\w+) +(\w+) +(\w+))",
           R"(\b((?:a|aa)+)b!?)",
           R"(\b((?:a?|b)*)b)",
           R"((\s*)(# ab[ab]+))",
           "([ab]+)://(a+)|([^ @]+)@([ab]+)",
           "abc/([ab]+)-([ab]+)-([ab]+)",
           "ab[ab]+[A-Z]",
           "([ab]{0,75})ab[ab]{0,75}",
           "((a.*?b|a)(b+)|" + pad + ")",
           "(([ab]*?)(ab|b)+(a*)|" + pad + ")",
           "((?:a?|b)*?a(b|a)+|" + pad + ")",
           "((a.*z|b)|" + pad + ")",
           "((ab){1,37}?)(a|ab)",
           "((a|ab){1,30})(b?)",
           "(a+)(?:\\n^b){0,40}a",
           "(?:[ab]{0,40}://([a-z]+)|[ab]{0,40}\\.([a-z]+))",
           "([a-z]{1,36}):/(/[^ ]+)",
           "(?:a[ab]{1,40}b|b[ab]{1,40}a)([ab]*)",
           "(?i:([ab]{0,40})A::B)",
           "(?:x{0,80}A..A|A..Ax{0,80})(b*)",
           "^([ab]*)(.*?)(a|ab)$",
           "^((?:a[^b]*?b|b[^a]*?a)*)(.*?) ([^!]*?)!$",
           "^(.*?)(ab)([^a]*)(a)$",
           "^(.*?)(a)[^a]*$",
           "^([^;]+);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^"
           ";]*);([^;]*)$",
           "a|",
           "((a?)*)",
           "(.)(.)()()()()()()()()|$",
           "(?m)^([ab]{1,99})$",
           "(?m)^.+$",
           "(?m)^[ab]{2,}$",
           "(?m)^a[ab]*$",
           "(?m)^[^!]*$",
           "(?m)^[ab]*$",
           "\\b([ab]{1,99})\\b"}) {
    Compiler parser{pat, true};
    parser.parse();
    auto& p = parser.p;
    std::vector<size_t> scratch;
    for (bool native : {true, false}) {
      auto r = native ? rexc::bytes::compile(pat)
                      : rexc::bytes::compile(pat, rexc::no_jit);
      assert(r);
      for (int trial = 0; trial < 54; ++trial) {
        std::string text;
        for (int j = 0; j < trial; ++j) text += "aaabbb! .\n"[rng() % 10];
        if (trial % 4 == 0) text += " aabbaba bbaaaa abba! abA::B aa://b aa.b";
        if (trial == 1) text = pad + "ab" + pad;
        if (trial == 2) text = "ab;;a;b;ab;;;aa;;z";
        if (trial == 3) text = std::string(1025, 'a') + "b";
        if (trial == 5) text = "aa://a.aa AzzAbba";
        if (trial == 6)
          text =
              "a\0a\xff"
              "bb"sv;
        if (trial == 7) text = "a ba! xxxx b !";
        if (trial == 8) text = "aababba";
        if (trial == 12) text = "abc\tdd";
        if (trial == 13) text = "aaaaaaaaa.";
        if (trial == 9) text = "ababbabb";
        if (trial == 10) text = "!Aaba Bbab abA # aba a://a abc/ab-a-ab a@b";
        if (trial == 11) text = "aaaba!  aaa bb aaaa   bbbbbb";
        assert(r->contains(text) == bool(r->search(text)));
        size_t lines = 0;
        for (View rest = text; !rest.empty();) {
          auto end = rest.find('\n');
          auto line = rest.substr(0, end);
          if (end != View::npos && line.ends_with('\r')) line.remove_suffix(1);
          lines += bool(r->search(line));
          if (end == View::npos) break;
          rest.remove_prefix(end + 1);
        }
        assert(rebar::matching_lines(*r, text) == lines);
        size_t pos = 0;
        std::vector<Capture> out(p.names.size());
        auto next = [&]() {
          std::fill(out.begin(), out.end(), Capture{});
          if (pos <= text.size())
            LargePlan::threads(p, text, Mode::search, pos, out.data(), scratch,
                               LargePlan::Bytes{p});
          if (out[0])
            pos = size_t(out[0]->data() - text.data()) + out[0]->size() +
                  out[0]->empty();
          return bool(out[0]);
        };
        auto check = [&](auto& m) {
          assert(next());
          for (size_t i = 0; i < out.size(); ++i) {
            assert(m[i] == out[i]);
            if (out[i]) assert(m[i]->data() == out[i]->data());
          }
        };
        for (auto& m : r->find_all(text)) check(m);
        assert(!next());
      }
    }
  }
  {
    for (View pattern : {"y", "([AB]c)$", "^abc$", "a$", "a[b-c]d$", "a[bc]+$",
                         "abcdxyz|AbcdXYZ|ABCDxyz|abcDXYZ|aBCdxyz|abcd|ABcdxxx|"
                         "abCDddd|abcDefgh"}) {
      auto r = rexc::bytes::compile(pattern);
      assert(r);
      for (size_t n = 0; n < 80; ++n) {
        std::string text =
            std::string(n, 'y') + "AbcdXYZabcdxyzabcDXYZABCDxyzabcdybcABcdxxx";
        if (n % 4 == 0) text += "Ac";
        if (n % 4 == 1) text += "abd";
        if (n % 4 == 2) text = "abc";
        Compiler parser{pattern, true};
        parser.parse();
        auto& p = parser.p;
        size_t pos = 0;
        std::vector<size_t> scratch;
        auto next = [&]() {
          Capture ref[2];
          LargePlan::threads(p, text, Mode::search, pos, ref, scratch,
                             LargePlan::Bytes{p});
          if (ref[0]) pos = ref[0]->data() - text.data() + ref[0]->size();
          return ref[0];
        };
        for (const auto& result : r->find_all(text)) {
          auto v = result.view();
          auto ref = next();
          assert(ref && *ref == v && ref->data() == v.data());
        }
        assert(!next());
      }
    }
  }
  // Long, arbitrarily wide separators and overlapping candidates must
  // produce exactly the same spans as the unpartitioned NFA.
  {
    View pattern = R"([ab]{3}\s+.{0,70}XY.{0,70}\s+[ab]{3})";
    auto re = rexc::bytes::compile(pattern);
    Compiler parser{pattern, true};
    parser.parse();
    auto& p = parser.p;
    auto gap = std::string(4096, ' ');
    auto pad = std::string(2048, '!');
    for (auto text :
         {pad + "aaa " + gap + "XY XY" + gap + " bbb" + pad + "aaa XY aaa",
          "aaa XY baa" + pad + "aaa XY bbb" + pad + "aaa XY aaa",
          "aaa " + std::string(70, 'x') + "XY" + std::string(70, 'x') + " bbb" +
              pad,
          pad + "aaa " + std::string(71, 'x') + "XY bbb",
          pad + std::string(1024, 'a') + " XY aaa" + pad}) {
      size_t pos = 0;
      std::vector<size_t> scratch;
      auto next = [&]() {
        Capture ref;
        LargePlan::threads(p, text, Mode::search, pos, &ref, scratch,
                           LargePlan::Bytes{p});
        if (ref) pos = ref->data() - text.data() + ref->size();
        return ref;
      };
      for (const auto& result : re->find_all(text)) {
        auto v = result.view();
        auto ref = next();
        assert(ref && *ref == v && ref->data() == v.data());
      }
      assert(!next());
    }
  }
  {
    auto saved = [] {
      auto range = rexc::bytes::compile(R"((?<key>[ab]{1,80})://([a-z]+))")
                       ->find_all("a://b bb://ac");
      auto it = range.begin();
      auto first = *it;
      ++it;
      assert((*it)["key"] == "bb" && (*it)[2] == "ac");
      return first;
    }();
    assert(saved["key"] == "a" && saved[2] == "b");
    auto re = rexc::bytes::compile(R"((a{256})|)");
    size_t hits = 0;
    for (auto m : re->find_all("abc")) {
      assert(m.view().empty() && !m[1]);
      ++hits;
    }
    assert(hits == 4);
    // Transition from participating captures to a run of empty matches.
    std::string input(259, 'a');
    auto range = re->find_all(input);
    auto it = range.begin();
    auto first = *it;
    ++it;
    assert(range.count() == 5);
    auto copy = it;
    for (size_t i = 256; i <= input.size(); ++i, ++it) {
      assert(it != range.end() && !(*it)[1]);
      assert((*it).view().data() == input.data() + i && (*it).view().empty());
    }
    assert(it == range.end() && (*copy).view().data() == input.data() + 256);
    assert(first[1] && first[1]->size() == 256);
  }
  auto wide = rexc::bytes::compile("a{256}");
  assert(wide && wide->test(std::string(256, 'a')) &&
         !wide->test(std::string(257, 'a')));
  assert(
      wide->search(std::string(3, '!') + std::string(300, 'a')).view().size() ==
      256);
  // Ensure that we actually exercise both the pair proof and cache limits.
  Compiled plan("([ab]{1,80}://[a-z]+)", false);
  InnerLiteral filter;
  filter.build(plan.program);
  assert(plan.scanner() && filter.needle.gap);
  auto r = rexc::bytes::compile("([ab]*a[ab]{16}z|q{80})");
  std::string text;
  for (int i = 0; i < 24000; ++i) text += rng() % 2 ? 'a' : 'b';
  text += "abbbbbbbbbbbbbbbbz";
  assert(r->search(text).view() == text);
  size_t count = 0;
  for (const auto& result : r->find_all(text)) {
    auto v = result.view();
    assert(v == text);
    ++count;
  }
  assert(count == 1);
}

// Compare the bounded probe with an unseeded ordered closure, including
// failed captures, lazy splits, nullable loops and budget exhaustion.
void short_subjects() {
  // Compare disjoint repeated fields, including failed records, against
  // the unoptimized ordered closure. Cover both contiguous and disjoint
  // sets of leading bytes, including starts beyond the first SIMD packet.
  for (auto pattern :
       {R"((?:[AX][a-z]+[ ]*){1,3})", R"((?:[AX][a-z]+[ ]*){2,4})",
        R"((?:[A-Z][a-z]+[ ]*){2,4})"}) {
    Compiler compiler{pattern, true};
    compiler.parse();
    auto& p = compiler.p;
    auto re = rexc::bytes::compile(pattern);
    std::vector<size_t> scratch;
    for (View text :
         {"", "A", "AAX", "AaBbXc", "AaXb", "AAXaXb", "AaX", "!AaXb", "!!AaX",
          "Aaa Xbb XXcc Ad ", "AaXaAbXcAdAe", "AaaA Ax Xy A", "Aa\xffXb Ab",
          "--------------------------------Aa Xb -- Aa Bd Xy",
          "A!A!A!A!A!A!A!A!A!A!A!A!A!A!A!A!Aa Xb "}) {
      size_t pos = 0, count = 0;
      auto range = re->find_all(text);
      auto it = range.begin();
      while (pos < text.size()) {
        Capture ref[1]{};
        LargePlan::threads(p, text, Mode::search, pos, ref, scratch,
                           LargePlan::Bytes{p});
        if (!ref[0]) break;
        assert(it != range.end() && (*it).view() == *ref[0] &&
               (*it).view().data() == ref[0]->data());
        ++it;
        ++count;
        pos = match_end(text, *ref[0]);
      }
      assert(it == range.end() && count == range.count());
    }
  }
  auto records = rexc::bytes::compile("(?:[A-Z][a-z]+\\s*){10,100}");
  std::string row;
  for (int i = 0; i < 10; ++i) row += "Word ";
  size_t seen = 0;
  for (const auto& result : records->find_all(row)) {
    auto v = result.view();
    assert(v == row);
    ++seen;
  }
  assert(seen == 1);

  for (View pattern : {R"((z{300})|\b(a(b|bb)*?)(b+)\b)",
                       R"((z{300})|((a|ab)+)(b*)$)", R"((z{300})|(a(b*)*c))",
                       R"((z{300})|((a)+)b)", R"((z{300})|((a+)+b))"}) {
    Compiler parser{pattern, true};
    parser.parse();
    auto& p = parser.p;
    Entry entry;
    assert(entry.build(p));
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    std::vector<size_t> scratch;
    for (std::string text :
         {"!abb abbb", "abbb", "aab", "ac", "abbbc", "a", "!"}) {
      for (size_t length : {0, 34, 70, 256}) {
        std::string input(length, 'a');
        input += text;
        for (size_t pos : {0, 1}) {
          Capture ref[8]{};
          LargePlan::threads(p, input, Mode::search, pos, ref, scratch,
                             LargePlan::Bytes{p});
          auto m = re->search(input, pos);
          for (size_t i = 0; i < p.names.size(); ++i) {
            assert(m[i] == ref[i]);
            if (ref[i]) assert(m[i]->data() == ref[i]->data());
          }
        }
        size_t start = 0;
        auto next = [&] {
          Capture ref[8]{};
          LargePlan::threads(p, input, Mode::search, start, ref, scratch,
                             LargePlan::Bytes{p});
          return ref[0];
        };
        size_t hits = 0;
        for (const auto& result : re->find_all(input)) {
          ++hits;
          auto v = result.view();
          auto ref = next();
          assert(ref && *ref == v && ref->data() == v.data());
          start = size_t(v.data() - input.data()) + v.size();
        }
        assert(!next());
        assert(re->find_all(input).count() == hits);
      }
    }
  }
  // Full match must keep trying alternatives after a shorter prefix wins.
  auto re = rexc::bytes::compile("ab.{0,20}c|ab.{0,20}cd");
  assert(re && re->prefix("abcd").view() == "abc");
  assert(re->test("abcd") && re->match("abcd").view() == "abcd");
  assert(!re->test("abcde"));
  assert(re->search("!abcd").view() == "abc");
  assert(!re->test("ab" + std::string(21, 'x') + "cd"));
}

// Compare every pair of bytes with the definition of equivalence. A word
// boundary must split intervals even if all explicit predicates agree.
void byte_partitions() {
  std::array<unsigned char, 256> columns{};
  std::array<Bits, 4> sets{};
  sets[0].range(60, 130);
  sets[1].range(32, 47);
  sets[1].range(128, 191);
  sets[2].range(192, 254);
  sets[3].set(255);
  for (int alphabet : {128, 256}) {
    for (bool boundary : {false, true}) {
      auto width = partition_bytes(columns, sets, alphabet, boundary, 128);
      assert(width > 0);
      for (int i = 0; i < alphabet; ++i) {
        assert(columns[i] < width);
        for (int j = 0; j < i; ++j) {
          bool same = !boundary || word(i) == word(j);
          for (auto& set : sets) same &= set.has(i) == set.has(j);
          assert((columns[i] == columns[j]) == same);
        }
      }
      assert(!partition_bytes(columns, sets, alphabet, boundary, width - 1));
    }
  }
  std::array<Bits, 8> distinct{};
  for (int c = 0; c < 256; ++c)
    for (int bit = 0; bit < 8; ++bit)
      if (c & (1 << bit)) distinct[bit].set(c);
  assert(!partition_bytes(columns, distinct, 256, false, 128));
  assert(partition_bytes(columns, distinct, 256, false, 256) == 256);
  for (int c = 0; c < 256; ++c) assert(columns[c] == c);
}

// Exercise both encodings of optional splits, the compact graph limit,
// ordered ties and overlapping tails against the unfiltered closure.
void planner_sweep() {
  // A recovered span cannot reproduce the preceding byte of a word
  // assertion. Even an oversized graph must retain the original subject.
  for (View pattern : {R"(\b(a+))", R"(\b(a+|z{256}))"}) {
    Compiled plan(pattern, false);
    Bidirectional scanner;
    assert(!scanner.build(plan.program) && !plan.scanner());
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    for (View text : {"ba", "aa", "!a", "bazz", "baaa", "z"}) {
      Capture expected[2];
      std::vector<size_t> scratch;
      LargePlan::threads(plan.program, text, Mode::search, 0, expected, scratch,
                         LargePlan::Bytes{plan.program});
      auto hit = re->search(text);
      for (size_t i = 0; i < 2; ++i) {
        assert(hit[i] == expected[i]);
        if (hit[i]) assert(hit[i]->data() == expected[i]->data());
      }
    }
  }
  Compiled split("ab(?:c|cd)|xy(?:d|dc)", false);
  TripleKeys triples;
  assert(
      !triples.add(split.program, split.program.code[split.program.entry].a, 0));
  assert(!split.engine.get<KeyChoices>());
  for (int n = 1; n <= 100; ++n) {
    auto gap = "[ab]{0," + std::to_string(n) + "}";
    auto pattern = "Ab" + gap + "ab|aB" + gap + "b|Ab" + gap + "abc";
    Compiled plan(pattern, false);
    assert(plan.engine.get<KeyChoices>() && plan.program.rows.empty());
    Compiler ref{pattern, true};
    ref.parse();
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    std::vector<size_t> scratch;
    for (int k : {n - 1, n, n + 1}) {
      std::string run(k, 'a');
      for (const auto& text : {"Ab" + run + "abc", "Ab" + run + "!",
                               "!aB" + run + "bAbabc", "Abab" + run + "ab"}) {
        auto oracle = [&](Mode mode, size_t start) {
          Capture hit;
          LargePlan::threads(ref.p, text, mode, start, &hit, scratch,
                             LargePlan::Bytes{ref.p});
          return hit;
        };
        auto check = [](Capture expected, Capture got) {
          assert(expected == got);
          if (got) assert(expected->data() == got->data());
        };
        auto full = oracle(Mode::full, 0);
        assert(bool(full) == re->test(text));
        check(full, re->match(text)[0]);
        check(oracle(Mode::prefix, 0), re->prefix(text)[0]);
        check(oracle(Mode::search, 1), re->search(text, 1)[0]);
        size_t start = 0;
        for (const auto& result : re->find_all(text)) {
          auto span = result.view();
          check(oracle(Mode::search, start), span);
          start = span.data() - text.data() + span.size();
        }
        assert(!oracle(Mode::search, start));
      }
    }
  }
  // A literal prefix can win a search and lose a whole match. Check
  // wrappers, distinct and shared keys, and the transition to a trie.
  std::string list = "word|(?:words)";
  for (int k = 2; k <= 64; ++k) {
    if (k > 2) list += "|word" + std::to_string(100 + k);
    auto re = rexc::bytes::compile(list);
    assert(re && re->prefix("words").view() == "word");
    assert(re->test("words") && re->match("words").view() == "words");
    assert(re->search("!!words").view() == "word");
    assert(!re->test("words!") && !re->contains("!!"));
  }
  for (View pattern : {"cat|dog|", "cat|dog|[a-z]+", "cat|dog|(?:bird)",
                       "cat|dog|bird", "a[b]+|ab[b]+", "ab|abc|abcd"}) {
    Compiler ref{pattern, true};
    ref.parse();
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    std::vector<size_t> scratch;
    for (View text : {"", "abcd", "abc", "abbb", "cat", "bird", "!dog", "?"}) {
      for (auto mode : {Mode::full, Mode::prefix, Mode::search}) {
        Capture expected;
        LargePlan::threads(ref.p, text, mode, 0, &expected, scratch,
                           LargePlan::Bytes{ref.p});
        auto m = mode == Mode::full     ? re->match(text)
                 : mode == Mode::prefix ? re->prefix(text)
                                        : re->search(text);
        assert(expected == m[0]);
        if (expected) assert(expected->data() == m.view().data());
        if (mode == Mode::full) assert(re->test(text) == bool(expected));
      }
    }
  }
  // Do not retry a long, overlapping suffix at every optional offset.
  Compiled costly("aa.{0,60}a{40}|bb.{0,2}c", false);
  assert(!costly.engine.get<KeyChoices>());
  Compiled anchored("^\\w{30}$", false);
  assert(anchored.rejects(std::string(31, 'a'), 0));
  // A nullable top-level choice cannot seed a bidirectional search.
  auto nullable = rexc::bytes::compile("abc.*x|def.*y|");
  assert(nullable && nullable->search("!").view().empty() &&
         nullable->search("!"));
}

static_assert(rexc::bytes::regex<"[a-z]">.find_all("a1bc").count() == 3);
static_assert(rexc::bytes::regex<"a*">.find_all("aa!").count() == 3);
static_assert(rexc::bytes::regex<"^abc$">.find_all("x").count() == 0);

template <rexc::Literal P>
void check_count() {
  auto dyn = rexc::bytes::compile(P.view());
  assert(dyn);
  std::string bytes;
  for (int i = 0; i < 512; ++i) bytes.push_back(char(i));
  for (size_t n = 0; n <= 320; ++n) {
    auto text = View(bytes).substr(n % 32, n);
    auto check = [&](auto range) {
      size_t expected = 0;
      for (auto it = range.begin(); it != range.end(); ++it) ++expected;
      assert(range.count() == expected);
      assert(range.count() == expected);
    };
    check(dyn->find_all(text));
    check(rexc::bytes::regex<P>.find_all(text));
  }
}

void range_entry_and_captures() {
  // The singleton probe can run before the general iterator checks width.
  auto literal = rexc::bytes::compile("ab");
  assert(literal && literal->find_all({}).count() == 0);
  for (auto s : {"", "a", "ab", "aba", "abab", "aababa"}) compare_range<"ab">(s);

  // An acyclic capture graph with both anchors can delay the Boolean
  // DFA. Check the same match before and after the first full test.
  for (auto pat : {R"(^((aaa)|(aa))$)", R"(^((ab)?|(a?))$)",
                   R"(^((a\b)|([ab]{1,3}))$)", R"(^(?:(a)|(b))?()$)"}) {
    auto re = rexc::bytes::compile(pat);
    assert(re);
    auto p = Compiler{pat}.build();
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (auto s : {""sv, "a"sv, "aa"sv, "aaa"sv, "ab"sv, "b"sv, "a!"sv, "ba"sv,
                   "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"sv}) {
      Capture expected[Names::compact]{};
      execute(p, s, Mode::full, 0, scratch.data(), expected);
      auto m = re->search(s);
      assert(re->test(s) == bool(expected[0]));
      auto again = re->match(s);
      for (size_t i = 0; i < p.names.size(); ++i) {
        assert(m[i] == expected[i] && again[i] == expected[i]);
        if (expected[i])
          assert(m[i]->data() == expected[i]->data() &&
                 again[i]->data() == expected[i]->data());
      }
      assert(!re->search(s, 1));
    }
  }
  // Test boundaries at EOF and before another byte, including chains
  // whose last field is fixed but an earlier run changes its position.
  for (const std::string text : {"", "a", "a!", "abc", "abc_", "abc ", "ab!",
                                 "aaaabc!", "aaaabcZ", "a!b", "ab\xff"}) {
    compare_range<R"(^(a)(.)\b)">(text);
    compare_range<R"(^(a+)(bc)\b)">(text);
    compare_range<R"(^(a)(b)(c)\b)">(text);
  }
  for (size_t n : {0, 1, 8, 9, 15, 32, 33, 88, 255, 256}) {
    std::string pattern, text(n, 'a');
    for (size_t i = 0; i < n; ++i) pattern += "(a)";
    auto re = rexc::bytes::compile(pattern);
    assert(re && re->capture_count() == n);
    auto m = *re->find_all(text).begin();
    assert(m && m[0] == text && !m[n + 1] && !m[View::npos]);
    for (size_t i = 1; i <= n; ++i)
      assert(m[i] == "a" && m[i]->data() == text.data() + i - 1);
  }
  {
    auto saved =
        *rexc::bytes::compile("^(a+);(b);(c);(d);(e);(f);(g);(h);(i);(j)?$")
             ->find_all("aa;b;c;d;e;f;g;h;i;")
             .begin();
    assert(saved[1] == "aa" && saved[9] == "i");
    assert(!saved[10] && !saved[11] && !saved[View::npos]);
  }
  for (auto pattern :
       {"aa", "x", "[ac]", ".abb|b", "(?:[A-Za-z]ab)?b", "a|aa", "aa|a"}) {
    for (size_t n : {0, 1, 31, 32, 63, 64, 95, 96, 97}) {
      std::string text(n, '-');
      for (auto tail :
           {"", "x", "aa", "aaa", "aaxxaa", "zabb", "zabbb", "bzabb"}) {
        auto s = text + tail;
        auto hits = rexc::bytes::compile(pattern)->find_all(s);
        auto re = rexc::bytes::compile(pattern);
        size_t pos = 0, count = 0;
        for (auto m : hits) {
          auto expected = re->search(s, pos);
          assert(expected && expected.view() == m.view() &&
                 expected.view().data() == m.view().data());
          pos = match_end(s, expected.view());
          ++count;
        }
        assert(!re->search(s, pos) && hits.count() == count);
      }
    }
  }
  for (auto pattern :
       {R"(^(?<first>[a-z]+);(b);(c);(d);(e);(f);(g);(h);(i);(j)$)",
        R"(^(?<first>[a-z]+);(b);(c);(d);(e);(f);(g);(h);(i);(j)?$)"}) {
    for (auto re : {rexc::bytes::compile(pattern),
                    rexc::bytes::compile(pattern, rexc::no_jit)}) {
      assert(re);
      for (size_t n : {1, 235, 236, 237, 238, 256}) {
        for (auto tail :
             {";b;c;d;e;f;g;h;i;j", ";b;c;d;e;f;g;h;i;", ";b;c;d;e;f;g;h;i;!"}) {
          auto text = std::string(n, 'a') + tail;
          auto ref = re->match(text);
          auto matches = re->find_all(text);
          assert(re->contains(text) == bool(ref));
          assert(matches.count() == size_t(bool(ref)));
          auto it = matches.begin();
          if (!ref) {
            assert(it == matches.end());
            continue;
          }
          auto saved = *it;
          ++it;
          assert(it == matches.end());
          assert(saved["first"] == ref[1]);
          for (size_t g = 0; g <= 11; ++g) {
            assert(saved[g] == ref[g]);
            if (saved[g]) assert(saved[g]->data() == ref[g]->data());
          }
        }
      }
    }
  }
  for (auto pat : {R"(\b(?:(?<six>\w{6})|(?<five>\w{5}))\b)",
                   R"((?:abc|abcd)([a-z]*))", R"((\s*)#\s*(data|code))",
                   R"((?m)^.*$)", R"(([^ @]+)@([^ @]+))", R"(^(a*?)(b*)$)"}) {
    auto re = rexc::bytes::compile(pat);
    assert(re);
    for (auto text : {"", "12345 123456 1234567", "abcabcd # data # code",
                      "abc@x", "!!!\n"}) {
      auto range = re->find_all(text);
      auto expected = re->search(text);
      assert(re->contains(text) == bool(expected));
      size_t n = 0;
      for (auto m : range) {
        assert(expected && expected.view().data() == m.view().data());
        for (size_t i = 0; i <= re->capture_count(); ++i)
          assert(expected[i] == m[i]);
        auto next = next_offset(text, m.view());
        expected = re->search(text, next);
        ++n;
      }
      assert(!expected && n == range.count());
    }
  }
}

void greedy_fallback_counts() {
  // An unsuccessful greedy alternative can prove a whole region empty.
  // Mix single-byte hits and missed exits across the bounded count cutoff.
  for (size_t n : {0, 1, 31, 255, 256, 257, 512}) {
    std::string run(n, 'A');
    for (auto tail : {"", "x", "xAA", "\nAAA\nxAA", "A!AAB"}) {
      compare_range<".*[^A-Z]|[A-Z]">(run + tail);
      compare_range<"[AB]*B|A">(run + tail);
      compare_range<"[AB]*x|B">(run + tail);
    }
  }
}

void bounded_counting() {
  // A search can stop at its first acceptance only when two nonempty
  // matches cannot fit. Check the threshold and both cold and warm rows.
  for (auto pattern : {R"([a-z]{4}.{0,150}z)", R"((?:abc|def).{0,160}?q)",
                       R"(\b(?:abc|xyz|dbe|ghj|aax|abf|bdf|abd|abz)\b)",
                       R"(^ *(\w+) +(\w+))", R"(^ *(?:((a+)))(b+))"}) {
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    for (auto text : {"", "abcdz", "abcdzabcdz", "abcdzzzz", "abcz", "abc abf",
                      "defqdefq", "defq", "   aaab", "   !ab", " a b", "!!!"}) {
      for (int repeat = 0; repeat < 2; ++repeat) {
        size_t count = 0;
        for (auto m : re->find_all(text)) {
          auto expected = re->search(text, m.view().data() - text);
          assert(expected && expected.view() == m.view());
          for (size_t g = 1; g <= re->capture_count(); ++g)
            assert(expected[g] == m[g]);
          ++count;
        }
        assert(bool(count) == bool(re->search(text)));
        assert(re->find_all(text).count() == count);
      }
    }
  }
  for (size_t n = 7; n <= 17; ++n) {
    std::string literal = "Q" + std::string(n - 2, 'a') + "Z";
    auto re = rexc::bytes::compile(literal);
    assert(re);
    for (size_t i = 0; i < n; ++i) {
      auto miss = literal;
      miss[i] = 'x';
      auto text = miss + literal;
      auto hit = re->search(text);
      assert(hit && hit.view().data() == text.data() + n);
      assert(re->find_all(text).count() == 1);
    }
  }
  {
    std::mt19937 random(1323);
    for (auto pattern :
         {R"(\b(a+)\b|ab)", R"((?m)^a+|b+$)", "a.*b|a", "(ab|a)+?", "a|ab",
          "a$|b", "a.*?b|a", "a(b|a)*b", "(?:a+)+b", "a*bc|b+d", "a[^a]*a|ab"}) {
      Compiler parser{pattern, true};
      parser.parse();
      auto& p = parser.p;
      assert(p.min_bytes);
      CountDfa dfa;
      std::vector<size_t> scratch;
      auto accepts = [&](int id, int c) { return p.sets[id].has(c); };
      assert(!dfa.count(p, std::string(257, 'a'), accepts));
      for (unsigned n = 0; n < 514; ++n) {
        std::string input(n % 257, 'a');
        for (auto& c : input) c = "aaabb_!\n\x80\0"[random() % 10];
        size_t expected = 0, pos = 0;
        while (pos < input.size()) {
          Capture ref[3]{};
          LargePlan::threads(p, input, Mode::search, pos, ref, scratch,
                             LargePlan::Bytes{p});
          if (!ref[0]) break;
          ++expected;
          pos = match_end(input, *ref[0]);
        }
        assert(dfa.count(p, input, accepts) == expected);
      }
    }
    for (auto pattern : {R"(\w+@\w+)", "[ab]+:[bc]+", "a+:b+?", "a+:[b:]+",
                         "[a:]+:b+", "a:b+", "(a+):(b+)"}) {
      auto re = rexc::bytes::compile(pattern);
      assert(re);
      for (size_t n : {0, 15, 16, 31, 127, 128, 129, 255, 256}) {
        auto text = std::string(n, ' ') + "a@bb@c a:bb:bbb aa:bb abc@d " +
                    std::string(299, 'a') + ":bb a:b";
        size_t pos = 0;
        for (auto& hit : re->find_all(text)) {
          auto ref = re->search(text, pos);
          assert(ref && ref.view() == hit.view() &&
                 ref.view().data() == hit.view().data());
          for (size_t i = 1; i <= re->capture_count(); ++i)
            assert(ref[i] == hit[i]);
          pos = match_end(text, ref.view());
        }
        assert(!re->search(text, pos));
      }
    }
    auto universal = rexc::bytes::compile("(?s)^(?<body>.*)()$");
    assert(universal);
    for (auto text : {""sv, "abc"sv, "ab\nc"sv}) {
      auto range = universal->find_all(text);
      assert(range.count() == 1);
      auto match = *range.begin();
      assert(match["body"] == text && match[2] == ""sv);
      assert(match[2]->data() == text.data() + text.size());
    }
    auto whole = rexc::bytes::compile("^a*b$");
    assert(whole && whole->find_all("aaab").count() == 1);
    assert(!whole->find_all("aaabx").count());
    assert(!whole->find_all("xaaab").count());
    for (auto pattern : {"^ab", "ab$", "^ab$"}) {
      auto range = rexc::bytes::compile(pattern)->find_all("ab");
      auto copy = range;
      assert(copy.count() == 1 && (*copy.begin()).view() == "ab");
      assert(rexc::bytes::compile(pattern)->find_all("xaby").count() == 0);
    }
  }
  // Warm the minimum-width matcher, then mix bytes from different
  // alternatives. The mask must preserve correlation through joins.
  for (auto pattern :
       {"(?:ab|cd){6}[0-9]{4}", "(?:ab|cd){7}[0-9]{2}", "(?:a^b|cd)[0-9]{14}",
        "(?:aa|bb|cc)(?:xy|zw)[0-9]{12}", "(?:aa|bb|ccc)(?:x?)*[ab]{14}",
        "(?:az|[a-z]k)(?:x|y)[0-9]{13}"}) {
    auto p = Compiler{pattern}.build();
    Bidirectional scanner;
    assert(scanner.build(p));
    auto re = rexc::bytes::compile(pattern);
    assert(re && p.min_bytes == 16);
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (int bits = 0; bits < 128; ++bits) {
      std::string sample;
      for (int j = 0; j < 7; ++j) sample += bits & (1 << j) ? "ab" : "cd";
      for (std::string text :
           {sample + "00", sample.substr(0, 12) + "0000",
            std::string("cd00000000000000"), std::string("aabababababababa"),
            std::string("cczw000000000000"), std::string("aky0000000000000")}) {
        if (bits & 1) text[(bits / 2) % text.size()] = 'b';
        Capture out[1]{};
        execute(p, text, Mode::search, 0, scratch.data(), out);
        assert(scanner.minimum_match(p, text) == bool(out[0]));
        assert(re->find_all(text).count() == size_t(bool(out[0])));
      }
    }
  }
  // The long forward walk keeps row offsets separate from acceptance.
  // Cross the short walk boundary on both accepting and pending loops.
  for (auto pattern : {"a+", "a+b|a+", "a+?b|a+", "a+(?:b.*z)?", "a.*?z|a.*",
                       "Oaka+|Pinea+", "Oak.*z|Pine.*z"}) {
    auto p = Compiler{pattern}.build();
    Bidirectional scanner;
    assert(scanner.build(p));
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (int n : {60, 61, 62, 63, 64, 65, 79, 80, 81, 255, 1024}) {
      auto run = std::string(n, 'a');
      for (auto text : {run, "Oak" + run + "b", "Pine" + run + "z",
                        run + "b" + run + "z!", run + "baaa\n" + run}) {
        Capture expected[inline_slots]{}, actual;
        execute(p, text, Mode::search, 0, scratch.data(), expected);
        assert(scanner.search(p, text, 0, actual));
        assert(actual == expected[0]);
      }
    }
  }
  // Counting only needs winning ends. Verify priority, lookahead, and
  // the transition from bounded counting to ordinary range iteration.
  for (auto pattern : {"ab|a", "a|ab", "a.*z|a", "a+?b|ab+", "ab+c"}) {
    auto program = Compiler{pattern}.build();
    Bidirectional scanner;
    assert(scanner.build(program));
    for (size_t length : {0, 1, 17, 511, 512, 513}) {
      std::string text;
      while (text.size() < length) text += "abbbcaa";
      text.resize(length);
      auto re = rexc::bytes::compile(pattern);
      size_t expected = 0;
      for (auto m : re->find_all(text)) ++expected;
      assert(scanner.count(program, text) == expected);
      assert(re->find_all(text).count() == expected);
    }
  }
  {
    auto many = rexc::bytes::compile("(z{300})|(a)(b)(c)(d)(e)(f)(g)(h)(i)");
    assert(many);
    for (size_t n : {0, 235, 236, 237, 238, 300}) {
      std::string text = std::string(n, '!') + "abcdefghi!abcdefghi";
      assert(many->find_all(text).count() == 2);
    }
  }
  check_count<"[a-z]">();
  check_count<R"([\x00-\x07a-zA-Z\x80-\x91\xFF])">();
  check_count<"[^x]">();
  check_count<"(a)">();
  check_count<"^a">();
  check_count<"a$">();
  check_count<"a*">();
  check_count<R"(\b\w+\b)">();
  check_count<"a{4}|">();
}

void existence_and_spans() {
  {
    auto re = rexc::bytes::compile(R"([a-z]+@[a-z]+)");
    for (size_t i = 0; i < 260; ++i) {
      auto text =
          std::string(i, '!') + "@@a@b@c.d@e!!" + std::string(270, '!') + "x@y";
      std::vector<View> spans;
      for (const auto& result : re->find_all(text)) {
        auto v = result.view();
        spans.push_back(v);
      }
      assert((spans == std::vector<View>{"a@b", "d@e", "x@y"}));
      assert(re->contains(text));
    }
    assert(!re->contains(std::string(1024, '@')));
    for (auto pat : {"(?:ab|c){1,150}xyz", "a{0,200}?b", "(a{127}b){3}",
                     "z{256}|", "^foo[xy]{0,180}bar$"}) {
      Compiler parser{pat, true};
      parser.parse();
      auto& p = parser.p;
      std::vector<size_t> width(p.code.size());
      for (size_t i = 1; i < p.code.size(); ++i) {
        auto n = p.code[i];
        width[i] = width[n.b] + (n.op == Op::byte);
        if ((n.op == Op::alt || n.op == Op::lazy) && size_t(n.a) < i)
          width[i] = std::min(width[i], width[n.a]);
      }
      assert(p.min_bytes == width[p.entry]);
    }
  }
  {
    // Existence may ignore a nullable suffix, but not a required assertion.
    // Compare against the unoptimized ordered NFA, including binary bytes.
    std::mt19937 rng(207);
    for (View pattern :
         {R"(([a-zA-Z][a-zA-Z0-9]*)://([^ /]+)(/[^ ]*)?)",
          R"(([ab][0-9]*?)::(x+)(yz)??)", R"(a[0-9]*:x+)", R"(a[0-9:]*::x+)",
          R"(([ab]+):::x+$)", R"(a[ab]*::x\b)", R"(a[ab]*::x(?:y|z))",
          R"(a[ab]*::x(?:y|))", R"(a[ab]*:::::::::x+)", R"(a[ab]*\x00\xffx+)"}) {
      auto re = rexc::bytes::compile(pattern);
      assert(re);
      Compiler parser{pattern, true};
      parser.parse();
      auto& p = parser.p;
      std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
      auto check = [&](View text) {
        Capture expected[inline_slots]{};
        execute(p, text, Mode::search, 0, scratch.data(), expected);
        assert(re->contains(text) == bool(expected[0]));
      };
      for (View text : {""sv, "::x"sv, "a::x"sv, "a::xy"sv, "a:::xx!"sv,
                        "a0::x"sv, "a123:x"sv, "a0:::x"sv, "a:::::::::x"sv,
                        "a0:///"sv, "00://x a123://z"sv, "ab\0\xffx"sv})
        check(text);
      for (int i = 0; i < 300; ++i) {
        std::string text(rng() % 96, ' ');
        for (auto& c : text) c = "ab1::://xyz "[rng() % 12];
        check(text);
      }
    }
  }
  {
    auto uri = rexc::bytes::compile(R"(([a-z]+)://([^ ]+))");
    assert(rebar::matching_lines(*uri, "a://\nb://\r\nc://d c://e\n!\nf://g") ==
           2);
    assert(rebar::matching_lines(*rexc::bytes::compile("^$"), "\n\r\nabc\n") ==
           2);
    assert(rebar::matching_lines(*rexc::bytes::compile(""), "") == 0);
    assert(rebar::matching_lines(*rexc::bytes::compile("x\\r$"), "x\r\nx\r") ==
           1);
    auto tokens = rexc::bytes::compile("(a+)|(b)|(c)|(d)|(e)|(f)|(g)|(h)|(i)");
    std::string spans;
    for (const auto& result : tokens->find_all("aab!?ci")) {
      auto v = result.view();
      spans += std::string(v) + "/";
    }
    assert(spans == "aa/b/c/i/");
    assert(tokens->find_all("aab!?ci").count() == 4);
    for (auto text : {"ax", "aa", "a_", "x!", " ab.", "acb", "a\\b"}) {
      compare<R"((ab\b)|(a\b)|(a+)|(b)|(c)|(d)|(e)|(f)|(g)|(x))">(text, 0);
      compare<R"((a)\b)">(text, 0);
      compare<R"((a)\\b)">(text, 0);
    }
  }
  {
    for (size_t n = 0; n < 67; ++n) {
      auto text = std::string("!abc") + std::string(n, 'd') + "e";
      compare<".bc(d|e)*$">(text, 1);
      compare<".bc(d|e)*$">(text, 2);
      compare<"^.bc(d|e)*$">(text.substr(1), 0);
      compare<".bc(d|e)*$">(text + "!", 0);
      compare<".bc(d|z)*$">(text, 1);
    }
    auto end = rexc::bytes::compile(".bc(d|e)*$");
    for (auto s : {"!abced"sv, "abc"sv, "abcde!"sv, ""sv}) {
      auto expected = end->search(s);
      size_t calls = 0;
      for (const auto& result : end->find_all(s)) {
        auto v = result.view();
        assert(v == expected.view() && v.data() == expected.view().data());
        ++calls;
      }
      assert(calls == size_t(bool(expected)));
    }
  }
}

void alternative_prefixes() {
  // More distinct four-byte prefixes than cache entries force collisions.
  // Include duplicates, prefix matches and both insertion orders.
  {
    std::string pat = "abcdlong|abcd|xy|xyz|abcd";
    for (int i = 0; i < 2600; ++i)
      pat += "|" + std::to_string(1000 + i) + "tail";
    pat += "|abcdlater|abcx|abc|xyza|1000tailmore";
    auto dict = rexc::bytes::compile(pat);
    assert(dict && dict->test("abcdlater") && dict->test("1000tailmore"));
    assert(dict->prefix("abcdlong").view() == "abcdlong");
    assert(dict->prefix("abcdlater").view() == "abcd");
    assert(dict->search("!abcx").view() == "abcx");
    assert(dict->search("!xyza").view() == "xy");
    for (int i = 0; i < 2600; ++i) {
      auto word = std::to_string(1000 + i) + "tail";
      assert(dict->test(word) && dict->search(word).view() == word);
      word.back() = 'x';
      assert(!dict->contains(word));
    }
  }
  for (auto pat :
       {"[a-z]shing", "[a-z]aa", ".abc|b", "(?:[a-z]ab)?b", "x|xy", "xy|x",
        R"(Alpha(?:\s*.+\s*){0,8}Beta|Beta(?:\s*.+\s*){0,8}Alpha)",
        "Alpha.{0,25}Beta|Beta.{0,25}Alpha"}) {
    auto re = rexc::bytes::compile(pat);
    assert(re);
    std::string text = "ashingaashingaaxyxabcbxaabbxy AlphaBeta\n";
    for (int i = 0; i < 40; ++i) {
      text += i % 2 ? "Beta" : "Alpha";
      for (int j = 0; j < i; ++j) text += "\n  \nnext";
      text += i % 2 ? "Alpha" : "Beta";
      text += std::string(74, '\n');
    }
    size_t pos = 0;
    for (const auto& m : re->find_all(text)) {
      auto expected = re->search(text, pos);
      assert(expected && expected.view() == m.view() &&
             expected.view().data() == m.view().data());
      pos = m.view().data() - text.data() + m.view().size() + m.view().empty();
    }
    assert(!re->search(text, pos));
  }

  {
    std::string pattern = R"(\bcat\b|ba+?r|foo$)";
    for (int i = 0; i < 500; ++i) pattern += "|uncommon" + std::to_string(i);
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    std::string s(5000, 'x');
    s += " cat baaar uncommon482 cat9 foo";
    std::vector<View> got;
    for (const auto& m : re->find_all(s)) got.push_back(m.view());
    assert((got == std::vector<View>{"cat", "baaar", "uncommon4", "foo"}));
  }

  for (int base = 0; base < 256; ++base) {
    char block[32];
    for (int i = 0; i < 32; ++i) block[i] = char(base + i);
    auto bits = WordRuns::mask(block);
    for (int i = 0; i < 32; ++i)
      assert(bool((bits >> i) & 1) == word((base + i) & 255));
  }
  for (auto prefix :
       {"longwordz|longword", "longword|longwordz", "l|longword"}) {
    std::string pat = prefix;
    for (int i = 0; i < 1200; ++i) pat += "|dictionary" + std::to_string(i);
    auto re = rexc::bytes::compile(pat);
    assert(re && re->test("dictionary999") && !re->test("dictionaryx"));
    auto expected = View(prefix).substr(0, View(prefix).find('|'));
    assert(re->prefix("longwordz").view() == expected);
    auto single = re->find_all("!longwordz");
    assert(single.count() == 1 && (*single.begin()).view() == expected);
    assert(!re->find_all("!xongwor").count());
    // Cross the SIMD window at every alignment, with bytes that alias
    // dictionary letters in the folded alphabet filter.
    for (size_t offset = 0; offset < 80; ++offset) {
      auto haystack =
          std::string(offset, '!') + "longwordz" + std::string(40, '#');
      auto match = re->search(haystack);
      assert(match && match.view() == expected &&
             match.view().data() == haystack.data() + offset);
    }
    assert(re->find_all("longwordzlongwordz").count() == 2);
    std::string text = "!longwordz  !dictionary999";
    auto m = re->search(text);
    assert(m && m.view() == expected && m.view().data() == text.data() + 1);
    assert(!re->search("!xongworx!"));
    size_t i = 0;
    for (const auto& result : re->find_all(text)) {
      auto v = result.view();
      assert(v == (i ? View("dictionary9") : expected));
      ++i;
    }
    assert(i == 2);
  }
  // Exercise fused trie transitions with terminal and internal nodes.
  // A miss on byte two must preserve a higher-priority single-byte hit.
  {
    std::string pat = "abc|ab|a|d|de|ef|ghij";
    for (int i = 0; i < 4096; ++i)
      pat += "|" + std::to_string(10000 + i) + "longdictionarykey";
    auto re = rexc::bytes::compile(pat);
    assert(re);
    for (auto word :
         {"a", "ab", "abc", "d", "ef", "ghij", "14095longdictionarykey"}) {
      assert(re->search(std::string("!") + word).view() == word);
      assert(re->search(std::string("!") + word + "!").view() == word);
    }
    assert(re->search("!de").view() == "d");
    assert(!re->search("!ghik"));
    assert(re->find_all("ab!a!de!ef!ghij!a").count() == 6);
  }
  // Long dictionary keys can straddle the end of an alphabet block.
  for (int width : {8, 11, 12, 15, 32}) {
    auto word = std::string(width - 1, 'a') + "b";
    std::string pat = word;
    for (int i = 0; i < 1200; ++i)
      pat += "|" + std::to_string(10000 + i) + std::string(width - 5, 'z');
    auto re = rexc::bytes::compile(pat);
    assert(re);
    for (int pos = 0; pos < 130; ++pos) {
      auto text = std::string(pos, '!') + word + std::string(70, ' ') + word;
      assert(re->find_all(text).count() == 2);
      auto m = re->search(text);
      assert(m && m.view() == word && m.view().data() == text.data() + pos);
    }
    // A reverse alphabet check can reuse the suffix after a separator.
    // The new bytes entering the window still have to be checked.
    for (int overlap = 1; overlap < width; ++overlap) {
      auto near = "!" + word.substr(0, overlap) + "!" + word;
      for (size_t start = 0; start <= size_t(overlap) + 2; ++start) {
        auto m = re->search(near, start);
        assert(m && m.view().data() == near.data() + overlap + 2);
      }
      auto miss = near.substr(0, near.size() - 1);
      assert(!re->contains(miss));
    }
  }
  // Exercise collisions in the four-byte prefix cache. A later shorter prefix
  // must cover an incomplete path without overriding earlier complete words.
  {
    std::string pattern = "abcdefghijk|abcdefgh|abcdefghi";
    for (int i = 0; i < 10000; ++i)
      pattern += "|alternative" + std::to_string(i);
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    assert(re->search("abcdefghijk").view() == "abcdefghijk");
    assert(re->search("abcdefghij!").view() == "abcdefgh");
    assert(re->search("alternative999").view() == "alternative9");
  }
  // Sweep SIMD seams and compare every span with the ordered machine.
  for (View pat :
       {"АБВ|ДЕЖ|жзю|ЖЗЮ", "中国|東京|京都|上海", "АБ|ДЕ|жз",
        "Abcd|ZQZQ|Xyza|Bbb", "Abc[a-z]+|Xyz[a-z]+", "(?i)abcd|efgh|xyza|abcde",
        "ZQZQZQZQZQ", R"(\w+\s+Abc)", R"(\b\w+bc\b)",
        "Abc.{0,6}Xyz|Xyz.{0,6}Abc", "^#.*coding:.*$"}) {
    auto re = rexc::bytes::compile(pat);
    assert(re);
    auto prog = Compiler{pat}.build();
    std::vector<size_t> scratch(bank_words(prog.code.size(), prog.names.size()));
    for (int n = 0; n < 135; ++n) {
      auto text = std::string(n, '!') +
                  "АБВ 京都 ЖЗЮ 中国 ДЕЖ жзю 上海 東京 Abcd Xyzab eFgH ABcde ab "
                  "Abc XyzaAbc " +
                  std::string(320, '!') + "ZQZQZQZQZQ" + std::string(32, 'Z') +
                  std::string(160, '!') + "ZQZQZQZQZQ";
      if (pat == "ZQZQZQZQZQ")
        text += std::string(1024, '-') + "Z!" + std::string(n + 512, '-') +
                "ZQZQZQZQZQ";
      if (pat.front() == '^') text = "#" + text + "coding:test";
      size_t start = 0;
      auto expected = [&] {
        Capture out[1]{};
        execute(prog, text, Mode::search, start, scratch.data(), out);
        return out[0];
      };
      for (const auto& result : re->find_all(text)) {
        auto v = result.view();
        auto ref = expected();
        assert(ref && ref->data() == v.data() && *ref == v);
        start = size_t(v.data() - text.data()) + v.size();
      }
      assert(!expected());
    }
  }
}

void multiline_ranges() {
  for (auto text : {"aaacbbbaa aabccabz", "aab\n aabbc\n", "ccc", "ab abbbb  a ",
                    "abababcab"}) {
    compare_range<"[abc]*[ac]|[ab]">(text);
    compare_range<"[ab]*c|a">(text);
    compare_range<"[abc]*c|[ab]">(text);
    compare_range<"[ab]*[ac]|b">(text);
    compare_range<R"(\b\w{2,}\b)">(text);
  }
  auto fields = rexc::bytes::compile(
      "^([a-z]+);(a*);(b*);(c*);(d*);(e*);(f*);(g*);(h*);(i*)$");
  rexc::bytes::Captures storage;
  assert(fields->search("abc;a;b;c;d;e;f;g;h;ii", storage)[10] == "ii");
  assert(!fields->search("abc;a;b;c;d;e;f;g;h;!", storage));
  auto lines = rexc::bytes::compile("(?m)^.*$");
  size_t index = 0;
  for (auto m : lines->find_all("x\n\nabc\n")) {
    std::string_view expected[] = {"x", "", "abc", ""};
    assert(index < 4 && m.view() == expected[index++]);
  }
  assert(index == 4);
  assert(lines->find_all("x\n\nabc\n").count() == 4);
  assert(lines->find_all("").count() == 1);
  auto repeated = rexc::bytes::compile("(?m)^[ab]{2,}$");
  auto sample = "x\na\naba\n\naaa!\nbb"sv;
  assert(repeated && repeated->find_all(sample).count() == 2);
  assert(repeated->search(sample, 5).view() == "bb");
  assert(
      rexc::bytes::compile("(?m)^a[ab]*$")->find_all("b\nab\nbbb\na").count() ==
      2);
  assert(rexc::bytes::compile("(?m)^(?s:.+)$")->search("a\nb\n").view() ==
         "a\nb\n");
  assert(lines->search("xy\nzz", 1).view() == "zz");
}

// Exercise both half-masks in a wide scan. The word can straddle the
// alignment prologue, either half, the scalar tail or the end of storage.
void aligned_literal_ranges() {
  for (View word : {"Cobalt", "Koala", "Pizzazz", "Arrow", "Al", "Tin"}) {
    auto re = rexc::bytes::compile(word);
    assert(re);
    for (size_t offset = 0; offset < 32; ++offset) {
      for (size_t position : {0, 31, 32, 63, 64, 95, 127, 128, 191, 192, 255,
                              256, 319, 383, 511}) {
        std::string buffer(offset + position, '.');
        buffer += word;
        buffer += word;
        buffer += std::string(127, '.');
        buffer += word;
        // Include an incomplete candidate with the same first two bytes.
        if (word.size() > 2 && position > 5)
          buffer.replace(offset + 1, 2, word.substr(0, 2));
        auto input = View(buffer).substr(offset);
        size_t start = 0, hits = 0;
        for (auto m : re->find_all(input)) {
          auto found = input.find(word, start);
          assert(found != View::npos && m.view() == word);
          assert(m.view().data() == input.data() + found);
          start = found + word.size();
          ++hits;
        }
        assert(hits == 3 && input.find(word, start) == View::npos);
        assert(re->find_all(input).count() == hits);
      }
    }
  }
}

// Alternating runs visit nonaccepting self-loops in both directions.
// The whitespace between fields can include any number of newlines.
void prefixed_loops() {
  for (View pattern :
       {R"(Oak(?:\s*.+\s*){0,6}Pine|Pine(?:\s*.+\s*){0,6}Oak)",
        R"((Oak)([^!?]+)(Pine)|(Pine)([^!]+)(Oak))", R"(Oak.*?Pine|Pine.*?Oak)",
        R"(Oak.*Pine|Pine.*Oak)", R"(Oak.{0,35}Pine|Pine.{0,35}Oak)",
        R"(Oak(?:[a-z]+|\s+)*Pine|Pine.*Oak)"}) {
    Compiler compiler{pattern, true};
    compiler.parse();
    const auto& p = compiler.p;
    Bidirectional scanner;
    assert(scanner.build(p));
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (int run : {15, 16, 31, 32, 63, 64, 127, 255}) {
      std::string body;
      for (int i = 0; i < run; ++i) body += "ax xy"[i % 5];
      auto text = "Oak" + body + "Pine\nOak" + body + "\r\n \n\t" + body +
                  "Pine\n\nPine" + body + "Oak!Oak" + body + "Pine";
      for (int i = 0; i < 23; ++i) text += "\nline";
      text += "Pine" + body + "\0\xff"s + "Oak" + body + "Pine";
      InnerLiteral::Cursor cursor;
      size_t start = 0, total = 0;
      auto range = re->find_all(text);
      auto it = range.begin();
      for (;;) {
        Capture expected[inline_slots]{};
        execute(p, text, Mode::search, start, scratch.data(), expected);
        auto hit = scanner.next(p, text, start, cursor, [](View) -> Capture {
          assert(false && "unexpected fallback");
          return {};
        });
        assert(hit == expected[0]);
        if (!hit) break;
        assert(hit->data() == expected[0]->data() && it != range.end());
        for (size_t i = 0; i < p.names.size(); ++i) {
          auto group = (*it)[i];
          assert(group == expected[i]);
          if (group) assert(group->data() == expected[i]->data());
        }
        start = match_end(text, *hit);
        ++it;
        ++total;
      }
      assert(it == range.end() && range.count() == total);
      assert(scanner.count(p, text) == total);
    }
  }
  for (View pattern :
       {R"(\b\w+zz\b)", R"(\b\w+\s+Oak\s+\w+\b)", R"(\b\w{3,}\b)"}) {
    Compiled c(pattern, true);
    assert(c.edge && c.edge->complete() && c.program.rows.empty());
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    for (View s : {"zz", "zzzz", " fizzz!", "one Oak two", "--_9zz", "tail."}) {
      std::vector<size_t> scratch(bank_words(c.program.code.size(), 1));
      for (size_t start = 0; start <= s.size(); ++start) {
        Capture expected[1]{};
        execute(c.program, s, Mode::search, start, scratch.data(), expected);
        auto hit = re->search(s, start);
        assert(hit[0] == expected[0]);
        if (hit) assert(hit.view().data() == expected[0]->data());
      }
      assert(re->test(s) == bool(re->match(s)));
    }
  }
}

void scan_boundaries() {
  // Tags may surround either of the runs preceding a mandatory delimiter.
  // Compare the original slot positions even when the first candidate fails.
  for (auto n : {0u, 1u, 15u, 31u, 63u, 127u, 128u, 257u}) {
    auto text = std::string(n, '!') + "@x a@! ab@xy b@yyy a  xyz aa xyz";
    for (size_t start = n; start <= n + 20; ++start) {
      compare<R"((?<left>[ab]+)@(?<right>[xy]+))">(text, start);
      compare<"((a+)( +))xyz">(text, start);
    }
    compare_range<R"((?<left>[ab]+)@(?<right>[xy]+))">(text);
    compare_range<"((a+)( +))xyz">(text);
    compare_range<"abc[de]+$">(text + "abcde");
    compare_range<"^.bc(d|e)">("abcde" + text);
  }
  // Exercise the same plan before and after its first Boolean verification.
  for (auto pattern :
       {"[ab]c$", "[ab]*bc$", "([ab]+)@([xy]+)", "(a+?)(b+)", "(.*?,){3}z"}) {
    auto p = Compiler{pattern}.build();
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (bool jit : {false, true}) {
      auto re = jit ? rexc::bytes::compile(pattern)
                    : rexc::bytes::compile(pattern, rexc::no_jit);
      assert(re);
      for (View text :
           {""sv, "ac"sv, "zbc"sv, "aabbc"sv, "ac\n"sv, "aa@x"sv, "aabb"sv,
            "aa@x!"sv, "a,b,,z"sv, "!a,b,c,z@"sv, ",,,x"sv}) {
        for (auto mode : {Mode::search, Mode::prefix, Mode::full}) {
          Capture out[Names::compact]{};
          execute(p, text, mode, 0, scratch.data(), out);
          auto m = mode == Mode::search   ? re->search(text)
                   : mode == Mode::prefix ? re->prefix(text)
                                          : re->match(text);
          for (size_t i = 0; i < p.names.size(); ++i) {
            assert(m[i] == out[i]);
            if (m[i]) assert(m[i]->data() == out[i]->data());
          }
          if (mode == Mode::search) assert(re->contains(text) == bool(out[0]));
          if (mode == Mode::full) assert(re->test(text) == bool(out[0]));
        }
      }
    }
  }
  // Compare both overlapping verification windows, including false
  // candidates with the right last byte and only one different byte.
  for (size_t width : {15, 16, 17, 24, 31, 32, 33, 48, 64}) {
    std::string word(width, 'a');
    word.back() = 'z';
    auto re = rexc::bytes::compile(word);
    assert(re && !re->find_all({}).count());
    assert(re->find_all(word + word).count() == 2);
    for (size_t i = 0; i < width; ++i) {
      auto near = word;
      near[i] = '!';
      auto text = near + word;
      auto range = re->find_all(text);
      assert(range.count() == 1);
      assert((*range.begin()).view().data() == text.data() + width);
    }
  }
  for (size_t i = 0; i < 224; ++i) {
    auto text = std::string(4544 + i, '-') + "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    compare<"ABCDEFGHIJKLMNOPQRSTUVWXYZ">(text, 0);
    text.back() = '!';
    compare<"ABCDEFGHIJKLMNOPQRSTUVWXYZ">(text, 0);
  }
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
    compare_range<"(?i)The">(text + "theThE THE");
    compare_range<R"(\s[a-zA-Z]{0,12}ing\s)">(
        pad + " ing wING thing  bbbing xxxxxxxxxxxxxing  abcing " + pad);
    compare_range<R"([!][ab]{0,5}aba[?])">(pad +
                                           "!aba?!aaaaaaba?!aaaaaaaba?!ababa?");
    compare_range<"(?i)[A-Z]ab">(pad + "AAb aab Aab");
    compare_range<"((?:ABCD|ABED)([a-z]{4}))">(pad + "ABEDabcd!ABCDaaaa");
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
        input + " http:/x://y https://a.b/c?d#e " + input + "://bc");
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
  static_assert(rexc::bytes::regex<"abcd|ab|bc">.search("xabcd").view() ==
                "abcd");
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
}

void interior_literals() {
  constexpr auto mail = rexc::bytes::regex<R"([\w\.+-]+@[\w\.-]+\.[\w\.-]+)">;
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
}

void range_reuse() {
  // A match can leave a tail in which only the empty alternative fits.
  // count() can consume that tail in one step, including the EOF match.
  for (auto pattern : {R"((?:ab){8}|)", R"(((ab){8,12})|)"}) {
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    for (size_t n = 0; n < 16; ++n) {
      auto text = "abababababababab"s + std::string(n, 'x');
      auto hits = re->find_all(text);
      size_t count = 0;
      for (auto m : hits) {
        assert(m.view().size() == (count == 0 ? 16 : 0));
        assert(m.view().data() == text.data() + (count ? count + 15 : 0));
        ++count;
      }
      assert(count == n + 2 && hits.count() == count);
    }
  }
  // A later positive vector must never hide an earlier lane. Vary the
  // second stream's offset and stop at the final legal candidate.
  for (size_t gap : {1, 4, 31, 32, 33}) {
    std::string s(512 + gap, 'x');
    s[511] = 'a';
    s[511 + gap] = 'b';
    for (size_t i = 0; i < 256; ++i) {
      s[i] = 'A';
      s[i + gap] = 'B';
      assert((scan_pair<false, true>(s, 0, 511, 'a', 'b', gap) == i));
      assert(scan_pair<false>(s, 0, 511, 'a', 'b', gap) == 511);
      assert(scan_pair<false>(s, 1, 510, 'a', 'b', gap) == View::npos);
      s[i] = s[i + gap] = 'x';
    }
  }
  // One or more hits in the overlapping final vector of a short class.
  auto pair = rexc::bytes::compile(R"([\x00\xff])");
  assert(pair);
  for (size_t n = 31; n <= 97; ++n) {
    std::string s(n, 'x');
    assert(!pair->find_all(s).count());
    for (size_t i = 0; i < n; ++i) {
      s[i] = '\xff';
      auto hits = pair->find_all(s);
      assert(hits.count() == 1 && (*hits.begin()).view().data() == s.data() + i);
      if (i + 1 != n) {
        s.back() = '\0';
        assert(pair->find_all(s).count() == 2);
        s.back() = 'x';
      }
      s[i] = 'x';
    }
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
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    auto s = "abcxxabc"sv;
    auto p = Compiler{pattern}.build();
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    size_t start = 0;
    Capture expected[Names::compact]{};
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
  for (size_t i = 0; i < 256; ++i) {
    auto s = std::string(5, char(i)) + " ..abc";
    compare<R"(\w+)">(s, 0);
    compare<R"([^A-Z]{2,})">(s, 1);
    compare<R"([\x80-\xff]*)">(s, 0);
  }
  for (auto pattern : {R"(\w+)", R"([ab]{2,})", R"(^.bc(d|e))"}) {
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    auto s = "abcd abcde"sv;
    auto p = Compiler{pattern}.build();
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    size_t start = 0;
    for (auto m : re->find_all(s)) {
      Capture expected[Names::compact]{};
      execute(p, s, Mode::search, start, scratch.data(), expected);
      assert(m[0] == expected[0] && m[1] == expected[1]);
      start = size_t(m.view().data() - s.data()) + m.view().size();
    }
    assert(!re->search(s, start));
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
    auto range = rexc::bytes::compile("^zbc(d|e)")->find_all(s);
    auto expected = s.starts_with("zbcd") || s.starts_with("zbce");
    assert((range.begin() != range.end()) == expected);
    for (auto m : range) assert(m[1] == s.substr(3, 1));
  }
  static_assert([] {
    size_t hits = 0;
    for (auto m : rexc::bytes::regex<"^a">.find_all("aa"))
      hits += m.view().size();
    return hits == 1;
  }());
  for (auto pattern :
       {"aaa", "aba", "aqj", "aqa", "The", "Twi", "a{3}", R"(\xff\0a)"}) {
    auto re = rexc::bytes::compile(pattern);
    auto p = Compiler{pattern}.build();
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    assert(re);
    for (size_t lane = 0; lane < 66; ++lane) {
      std::string s(lane, '.');
      for (int i = 0; i < 5; ++i) s += "aaaabaabaTwiTheaqjaqa\xff\0a"s;
      size_t start = 0;
      for (auto m : re->find_all(s)) {
        Capture expected[Names::compact]{};
        execute(p, s, Mode::search, start, scratch.data(), expected);
        assert(expected[0] && m.view() == expected[0] &&
               m.view().data() == expected[0]->data());
        start = size_t(m.view().data() - s.data()) + m.view().size();
      }
      Capture expected[Names::compact]{};
      execute(p, s, Mode::search, start, scratch.data(), expected);
      assert(!expected[0]);
    }
  }
}

void folded_and_empty_matches() {
  // Follow folded candidates with exact verification. Bit 5 also aliases
  // punctuation, and only one of the candidate branches may be valid.
  for (size_t pos = 0; pos <= 67; ++pos) {
    auto pad = std::string(pos, '!');
    compare_range<"(?i)abc[a-z]+|def[a-z]+">(pad + "ABxDEfX!aBCdd!aBc");
    compare_range<"[aA]b@x+|[aA]b`y+">(pad + "ab`x!Ab@x!ab@y!Ab`yy");
    compare_range<R"(\w$)">(pad + "x");
    compare_range<R"(\w$)">(pad);
    compare_range<"[a-z]*ax$">(pad + "aaaaax");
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
    for (auto m : rexc::bytes::regex<"the">.find_all(s)) {
      assert(m.view() == "the");
      ++hits;
    }
    assert(hits == 5);
  }
  auto saved = rexc::bytes::compile("abc")->search("abc");
  assert(saved && saved[0] == "abc" && !saved[1] && !saved["name"]);
  for (auto pattern : {"a*", "(a*)", "a?", "a|", "[ab]*"}) {
    auto re = rexc::bytes::compile(pattern);
    assert(re);
    size_t hits = 0;
    for (auto m : re->find_all("a")) {
      assert(m.view() == (hits == 0 ? "a" : ""));
      ++hits;
    }
    assert(hits == 2);
  }
}

void candidate_offsets() {
  // Compare offsets and every capture with the unfiltered ordered runner.
  static_assert(rexc::bytes::regex<"^.bc(d|e)">.search("xbcdZ").group<1>() ==
                "d");
  static_assert(!rexc::bytes::regex<"^zbc(d|e)">.search("zbcd", 1));
  static_assert(
      rexc::bytes::regex<"((?:ABCA|ACBA)([01]{2}))">.search("ABBA10ACBA01").group<2>() ==
      "01");
  static_assert(rexc::bytes::regex<".*.*=.*">.search("x\na=b\nc").view() ==
                "a=b");
  static_assert(rexc::bytes::regex<R"([a-z]+://[a-z]+[a-z/]+(?:\?[0-9]*)?)">.search("x://q x://a/?12!").view()=="x://a/?12");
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
}

void randomized_search_and_cache() {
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
  constexpr auto anchored = rexc::bytes::regex<"^.bc(d|e)*$">;
  static_assert(anchored.match("abcde").group<1>() == "e");
  static_assert(!anchored.prefix("abcde!"));
  static_assert(!anchored.search("abc")[1]);
  auto end = rexc::bytes::compile(".bc(d|e)*$");
  assert(end->prefix("abcde")[1] == "e");
  assert(!end->prefix("xabcde"));
  assert(!end->match("xabcde"));
  for (size_t n : {0, 1, 29, 30, 31, 32, 64}) {
    std::string s = std::string(550, 'x') + "'" + std::string(n, 'a') + "!'q?'";
    compare<R"(["'][^"']{0,30}[?!.]["'])">(s, 0);
    compare<R"(["'][^"']{0,30}[?!.]["'])">(s, 551);
  }
  // Recycle several cache generations with and without a pending
  // lower priority accept. Compare both hit length and starting address.
  for (int trial = 0; trial < 16; ++trial) {
    std::string input = "!!";
    for (int i = 0; i < 3000; ++i) input += "ab"[rng() % 2];
    if (trial % 2) input += "aaaaaaaz";
    for (View pat :
         {"[ab]*a[ab]{6}z|a", "[ab]*a[ab]{6}z", "[ab]*a[ab]{6}z|b+"}) {
      auto prog = Compiler{pat}.build();
      Capture fast, ref;
      assert(LazySearch::search(prog, input, 1, &fast));
      std::vector<size_t> scratch;
      LargePlan::threads(prog, input, Mode::search, 1, &ref, scratch,
                         LargePlan::Bytes{prog});
      assert(fast == ref && (!ref || ref->data() == fast->data()));
    }
  }
  // Check that the subset cache is used, and that oversized closures
  // request a fresh search without publishing a partial result.
  auto p = Compiler{"(?:ab|a)+c|ab"}.build();
  Capture result;
  assert(LazySearch::search(p, "xxabac", 0, &result) && result == "abac");
  p = Compiler{"[ab]{0,40}c"}.build();
  result.reset();
  assert(!LazySearch::search(p, "abc", 0, &result) && !result);
  auto big = rexc::bytes::compile("[ab]{0,40}c");
  assert(big->search(std::string(1024, 'x') + "abc").view() == "abc");
}

int main() {
  byte_partitions();
  // False candidates and multiple successful matches in the same block.
  // Every alignment also crosses a block seam or reaches the scalar tail.
  for (size_t offset = 0; offset < 65; ++offset) {
    std::string prefix(offset, '_');
    compare_range<R"(["'][^"']{0,13}[!?]["'])">(
        prefix + R"("xx"!?''a!"'b?'""c!"'abc" 'abc!' '!' "?" )" +
        std::string(64, '_'));
    compare_range<"[a-f][^x-z]{4}x">(prefix + "abxxxaxaaaaxb1234xcaaaaxa4444xx" +
                                     std::string(64, 'x'));
    compare_range<R"([\x80-\xff][^\x00]{3}\x00)">(
        prefix + std::string("\xffxyz\0\x80___\0", 10) + std::string(64, '\0'));
  }
  for (auto text : {"first second {last}", "first {one} {two}", " {x}",
                    "a {bad} trailing", "a\nb {c}", " {{}"}) {
    compare<R"(^(.*?) \{([^}]*)\}$)">(text, 0);
  }
  for (auto start : {"A", "BC", "EFG"}) {
    auto input = start + std::string(17, 'Z');
    compare_range<"(?:A|BC|EFG)([A-Z]{17})">(input);
    input.back() = '0';
    compare_range<"(?:A|BC|EFG)([A-Z]{17})">(input);
  }
  compare_range<"(?:bird|boat)([A-Z]{16})!">("boatZZZZZZZZZZZZZZZZ?");
  compare_range<"(?:bird|boat)([A-Z]{16})$">("birdZZZZZZZZZZZZZZZZ");
  compare_range<
      "ab|cd|ef|gh|ij|kl|mn|op|qr|st|uv|wx|yz|(?:0123456789)|(?:[0-9]+)">(
      "uv42yz1234");

  compare_range<"<[^>]*>">("a<><a<b><unclosed");
  compare_range<R"(\|[^|][^|]*\|)">("||text|||more|tail");
  compare_range<"agg[act]taaa|ttta[agt]cct">(
      "aggt taaaaggataa atttagcctaggataaa");
  compare_range<
      "(?:Abcd)|(?:ABcD)|(?:aBCd)|(?:abcd)|AbCd|ABCd|abcD|aBcd|ſbcd|ſbCd">(
      std::string(96, 'A') + "AbcDſbcdabcdſbCd");
  for (auto prefix : {"CASE", "COST", "CAST", "CATS"}) {
    auto text = prefix + std::string(16, 'Z');
    compare_range<"((?:CASE|COST|CAST)([A-Z0-7]{16}))">(text);
    text.back() = '8';
    compare_range<"((?:CASE|COST|CAST)([A-Z0-7]{16}))">(text);
  }
  {
    auto re = rexc::bytes::compile("((?:ab|xy)[A-Z]{270})+");
    assert(re);
    auto text = "xy" + std::string(270, 'M');
    assert(re->find_all(text).count() == 1);
    assert(re->search(text).view() == text);
    text.back() = '!';
    assert(!re->find_all(text).count());
    text.back() = 'M';
    text.front() = 'a';
    assert(!re->find_all(text).count());
  }
  // A hit before the requested offset must not leak into the first
  // aligned block. Exercise every alignment, including the short tail.
  for (size_t offset = 1; offset <= 64; ++offset) {
    std::string text(4353, '.');
    text[offset - 1] = '#';
    for (int delta : {0, 63, 64, 127, 128, 129, 255, 256, 4095, 4096, 4288}) {
      text[offset + delta] = '#';
      assert(rexc::detail::sparse_byte(text, offset, '#') == offset + delta);
      text[offset + delta] = '.';
    }
    assert(rexc::detail::sparse_byte(text, offset, '#') == std::string::npos);
  }
  range_entry_and_captures();
  greedy_fallback_counts();
  bounded_counting();
  planner_sweep();
  short_subjects();
  existence_and_spans();
  alternative_prefixes();
  interval_search();
  search_plans();
  multiline_ranges();
  prefixed_loops();
  aligned_literal_ranges();
  scan_boundaries();
  interior_literals();
  range_reuse();
  folded_and_empty_matches();
  candidate_offsets();
  randomized_search_and_cache();
}

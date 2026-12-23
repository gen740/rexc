#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <ranges>
#include <rexc/diagnostics.hh>
#include <rexc/dynamic.hh>
#include <rexc/static.hh>
#include <rexc/tuple.hh>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../bench/rebar/lines.hh"

using namespace std::literals;
namespace u = rexc;

static_assert(std::ranges::input_range<u::Regex::Range>);
static_assert(
    std::same_as<std::ranges::range_value_t<u::Regex::Range>, u::Match>);
static_assert(!std::is_constructible_v<u::Regex, std::string_view>);
static_assert(!std::is_constructible_v<u::bytes::Regex, std::string_view>);

constexpr auto letters = u::regex<R"(\b(?<word>\pL+)\b)">;
static_assert(letters.search("!猫β").group<"word">() == "猫β");
static_assert(letters.search("🦊猫").view() == "猫");
static_assert(!letters.search("𐐀猫", 4));
static_assert(letters.search("\xf0\x90猫"sv, 2).view() == "猫");
static_assert(letters.match("ЁЖ").group<1>() == "ЁЖ");
static_assert(letters.prefix("abc!").view() == "abc");
static_assert(!letters.search("猫β", 1));
static_assert(u::regex<"(?i)σка">.test("ςКА"));
static_assert(u::regex<R"(\p{L}{256})">.capture_count() == 0);
static_assert(u::regex<R"([\w&&\p{Greek}]+)">.test("Ωβ"));

// Lower every program explicitly. The optimized planner can represent a
// counted repeat without emitting the instructions required by threads().
struct ScalarOracle {
  rexc::unicode::impl::Alphabet alphabet;
  rexc::detail::Program program;

  explicit ScalarOracle(std::string_view pattern) {
    rexc::detail::Compiler compiler{pattern, true};
    compiler.parse_tree(&alphabet);
    compiler.lower_tree();
    program = std::move(compiler.p);
  }
};

// Compare optimized search with the ordered scalar machine, including
// offsets inside an encoding and equal strings at different addresses.
void check_search(const u::Regex& re, const ScalarOracle& plan,
                  std::string_view input, size_t offset = 0) {
  auto pos = rexc::utf8::impl::boundary(input, offset);
  std::vector<rexc::detail::Capture> expected(plan.program.names.size());
  std::vector<size_t> scratch;
  rexc::detail::LargePlan::threads(
      plan.program, input, rexc::detail::Mode::search, pos, expected.data(),
      scratch, rexc::unicode::impl::Cursor{plan.alphabet});
  auto got = re.search(input, offset);
  for (size_t k = 0; k < expected.size(); ++k) {
    assert(got[k] == expected[k]);
    if (got[k]) assert(got[k]->data() == expected[k]->data());
  }
}

void check_range(const u::Regex& re, std::string_view text) {
  size_t pos = 0, hits = 0;
  for (const auto& m : re.find_all(text)) {
    ++hits;
    auto expected = re.search(text, pos);
    assert(expected && expected.view() == m.view() &&
           expected.view().data() == m.view().data());
    for (size_t i = 1; i <= re.capture_count(); ++i) {
      assert(m[i] == expected[i]);
      if (m[i]) assert(m[i]->data() == expected[i]->data());
    }
    pos = m.view().data() - text.data() + m.view().size() + m.view().empty();
  }
  assert(pos > text.size() || !re.search(text, pos));
  assert(re.find_all(text).count() == hits);
}

template <rexc::Literal P>
void compare_static() {
  constexpr auto fixed = u::regex<P>;
  auto dynamic = u::compile(P.view());
  assert(dynamic && dynamic->capture_count() == fixed.capture_count());
  for (auto text : {""sv, "a b"sv, "Αβ!猫42Ёé"sv, "Καλημέρα"sv, "Иван 123"sv,
                    "ΩſkK!猫"sv, "a\xff!猫"sv, "a\0b"sv, "１２３"sv, "🦊𐐀猫 β"sv,
                    "\x80\xf0\x90猫 a\xc2"sv}) {
    auto equal = [&](auto x, auto y) {
      assert(bool(x) == bool(y));
      for (size_t i = 0; i <= fixed.capture_count(); ++i) {
        assert(x[i] == y[i]);
        if (x[i]) assert(x[i]->data() == y[i]->data());
      }
    };
    equal(fixed.match(text), dynamic->match(text));
    equal(fixed.prefix(text), dynamic->prefix(text));
    for (size_t i = 0; i <= text.size() + 1; ++i)
      equal(fixed.search(text, i), dynamic->search(text, i));
    auto range = dynamic->find_all(text);
    auto it = range.begin();
    assert(range.count() == fixed.find_all(text).count());
    for (auto m : fixed.find_all(text)) {
      assert(it != range.end());
      equal(m, *it);
      ++it;
    }
    assert(it == range.end());
  }
}

static_assert(u::regex<R"(^\pL{8}$)">.match("δδδδδδδδ"));
static_assert(!u::regex<R"(^\pL{8}$)">.match("δδδδδδδδδ"));

static_assert(rexc::regex<"">.find_all({}).count() == 1);
static_assert(rexc::bytes::regex<"">.find_all({}).count() == 1);
static_assert(rexc::regex<"a|">.find_all("a猫").count() == 3);
static_assert(rexc::bytes::regex<"a|">.find_all("a猫").count() == 5);
static_assert(rexc::regex<".">.test("猫"));
static_assert(!rexc::bytes::regex<".">.test("猫"));
static_assert(rexc::regex<R"(\w+)">.contains("!猫!"));
static_assert(!rexc::bytes::regex<R"(\w+)">.contains("!猫!"));
static_assert(rexc::regex<R"(\d+)">.test("１２"));
static_assert(!rexc::regex<"[0-9]+">.test("１２"));
static_assert(rexc::regex<"[ぁ-ん]+">.search("!かな").view() == "かな");
static_assert(rexc::regex<"[ぁ-ん]+">.search("かな", 1).view() == "な");

template <class Compile, class Buffer>
void check_capture_storage(Compile compile, Buffer caps) {
  auto keywords = compile("(alpha)|beta|(gamma)");
  assert(keywords);
  auto plain = keywords->search("beta");
  assert(plain && !plain[1] && !plain[2] && !plain[std::string_view::npos]);
  auto tagged = keywords->search("gamma");
  assert(tagged[2] == "gamma" && !tagged[3] && !tagged[std::string_view::npos]);
  // Exercise both sides of the inline name table, including gaps and a
  // trailing unnamed group. The compiled regex owns the names.
  auto mixed = compile(
      std::string("(?<first>a)()(?<third>c)(?<fourth>d)()()(?<last>g)()"));
  assert(mixed);
  auto fields = mixed->match("acdg");
  assert(fields["first"] == "a" && fields[2] == "" && fields["third"] == "c");
  assert(fields["fourth"] == "d" && fields[6] == "" && fields["last"] == "g");
  assert(fields[8] == "" && !fields["missing"]);
  assert(!compile("()()()(?<dup>d)()(?<dup>g)"));
  for (size_t n : {3, 4, 8, 9, 32, 33}) {
    std::string pattern = "^(?<first>a)?";
    for (size_t i = 2; i < n; ++i) pattern += "()";
    auto re = compile(pattern + "(?<last>b+)$");
    assert(re);
    auto owned = re->match("abbb");
    auto copy = owned;
    assert(re->search("abbb", caps)[n] == "bbb");
    assert(!re->search("!", caps));
    auto hit = re->search("b", caps);
    assert(hit && hit[0] == "b" && !hit["first"] && !hit[1]);
    assert(hit[n - 1] == "" && hit[n] == "b" && !hit[n + 1]);
    assert(copy["first"] == "a" && copy["last"] == "bbb");
  }
}

static_assert(u::regex<R"((?i:[[:upper:]]+))">.test("ſKAz"));
static_assert(!u::regex<R"((?i:[[:^lower:]]))">.test("K"));

void shared_predicates() {
  // A union must not widen the cached predicate used outside that union.
  auto re = u::compile(R"(\d(?:\d|猫|\p{Greek})\d)");
  assert(re && re->test("١猫۲") && re->test("123") && re->test("1λ2"));
  assert(!re->test("猫猫1") && !re->test("1猫λ"));
  auto flags = u::compile(R"((?i:αβ)αβ(?s:.)\pL.)");
  assert(flags && flags->test("ΑΒαβ\n猫!"));
  assert(!flags->test("ΑΒΑΒ\n猫!") && !flags->test("ΑΒαβ\n猫\n"));
  auto names = [] {
    std::string pattern = R"((?<left>\p{L}+):(?<right>[\p{L}\d]+))";
    return u::compile(pattern);
  }();
  assert(names);
  auto m = names->match("Ωλ:猫2");
  assert(m && m["left"] == "Ωλ" && m["right"] == "猫2");
  auto classes = u::compile(R"([aβ](?:[aβ]|[cδ])[aβ])");
  assert(classes && classes->test("aδβ") && !classes->test("δδβ") &&
         !classes->test("aδδ"));
  assert(!u::compile(R"(\p{Letter}\p{Letter}\p{Letter)"));
}

void single_scalar_pages() {
  using rexc::unicode::impl::ScalarIds;
  using rexc::unicode::impl::ScalarSingle;
  ScalarOracle plan(R"([\x{101}\x{201}\x{10ffff}]x|\p{Any})");
  assert(ScalarSingle::supports(plan.program, plan.alphabet));
  ScalarSingle scanner;
  scanner.build(plan.program, plan.alphabet);
  const auto& ids = scanner.ids;
  assert(!ids.empty());
  // The pages starting at U+0100 and U+0200 have identical content.
  const auto first = ids.index[0];
  assert(first >= 256);
  assert(ids.index[first + 256 / ScalarIds::page_size] ==
         ids.index[first + 512 / ScalarIds::page_size]);
  assert(ids.index[1] == ids.index[ScalarIds::blocks - 2]);
  for (int c = 0; c < 0x110000; ++c) {
    unsigned bits = 0;
    for (size_t i = 0; i < plan.alphabet.sets.size(); ++i)
      if (plan.alphabet.sets[i].has(c)) bits |= 1u << i;
    assert(scanner.classes[ids[c]].bits == bits);
  }

  // Page-aligned classes in a split block need no mixed-page hash table.
  ScalarOracle aligned(R"([\x{100}-\x{1ff}]{2}|\p{Any})");
  ScalarSingle spans;
  spans.build(aligned.program, aligned.alphabet);
  assert(spans.ids[255] != spans.ids[256] && spans.ids[255] == spans.ids[512]);

  ScalarOracle uniform(R"([\x{800}-\x{fff}]{2}|\p{Any})");
  assert(ScalarSingle::supports(uniform.program, uniform.alphabet));
  ScalarSingle direct;
  direct.build(uniform.program, uniform.alphabet);
  assert(!direct.ids.empty() && !direct.ids.pages);
  assert(direct.ids[2047] != direct.ids[2048] &&
         direct.ids[2047] == direct.ids[4096]);

  // Split every block with a distinct page. The directory and its page
  // numbers must both reach beyond 255, even with just two classes.
  rexc::unicode::impl::Alphabet alphabet;
  auto& marks = alphabet.sets.emplace_back();
  for (int b = 0; b < ScalarIds::blocks; ++b) {
    int start = b * ScalarIds::block_size;
    for (int bit = 0; bit < 10; ++bit)
      if ((b + 1) & (1 << bit)) marks.add(start + bit, start + bit);
  }
  alphabet.sets.emplace_back().add(0, 0x10ffff);
  ScalarIds dense;
  uint32_t masks[256];
  assert(dense.build(alphabet, masks) == 2);
  for (int b = 0; b < ScalarIds::blocks; ++b) {
    for (int bit = 0; bit < 10; ++bit)
      assert(masks[dense[b * ScalarIds::block_size + bit]] ==
             (2u | ((b + 1u) >> bit & 1u)));
  }

  // Eight overlapping sets give every scalar in U+0100..01FF a
  // different mask. The 257th mask must leave the scanner disabled.
  std::string pattern;
  for (int bit = 1; bit <= 128; bit *= 2) {
    pattern += '[';
    for (int i = 0; i < 256; ++i)
      if (i & bit) {
        pattern += char(0xc4 | (i >> 6));
        pattern += char(0x80 | (i & 63));
      }
    pattern += ']';
  }
  for (bool extra : {false, true}) {
    ScalarOracle p(pattern + (extra ? R"(\x{200}|\p{Any})" : R"(|\p{Any})"));
    assert(ScalarSingle::supports(p.program, p.alphabet));
    ScalarSingle s;
    s.build(p.program, p.alphabet);
    assert(s.ids.empty() == extra);
    if (!extra) assert(s.ids[0x1ff] == 255);
  }
}

int main() {
  single_scalar_pages();
  // A default view is a valid empty subject. A non-null zero-length
  // slice must retain its address, even when it points one past the end.
  {
    constexpr auto pattern = R"((?<x>\p{Greek})?(?<y>\p{Han}*))";
    auto dynamic = rexc::compile(pattern);
    assert(dynamic);
    auto check = [](const auto& re) {
      for (auto s : {std::string_view{}, "x"sv.substr(1)}) {
        auto verify = [&](auto m) {
          assert(m && m[0] && !m["x"] && m["y"] && m["y"]->empty());
          assert(m.view().data() && m.view().data() == m[2]->data());
          if (s.data()) assert(m[2]->data() == s.data());
        };
        verify(re.match(s));
        verify(re.prefix(s));
        verify(re.search(s));
        assert(re.test(s) && re.contains(s));
        auto all = re.find_all(s);
        assert(all.count() == 1);
        for (auto m : all) verify(m);
      }
    };
    check(*dynamic);
    check(rexc::regex<R"((?<x>\p{Greek})?(?<y>\p{Han}*))">);
  }
  {
    auto re = u::compile(R"(\b(?:([а-я]{2})|([а-я]{3})|([а-я]{2}))\b)");
    assert(re && re->test("мир") && !re->test("мир!"));
    assert(re->contains("!мы!") && !re->contains("1мы!"));
    auto pair = re->match("мы");
    assert(pair && pair[1] == "мы" && !pair[2] && !pair[3]);
    assert(re->prefix("мир!")[2] == "мир");
    check_range(*re, "мы мир, миры 1мы мы! мир");
  }
  // Case-insensitive literal construction and the general class closure
  // must agree even for equivalence classes with several reverse mappings.
  for (auto pair : rexc::unicode::impl::folds) {
    for (int scalar : {pair.from, pair.to}) {
      rexc::unicode::impl::Set literal, reference;
      literal.folded_literal(scalar);
      reference.add(scalar, scalar);
      reference.fold();
      assert(rexc::unicode::impl::same_ranges(literal.spans, reference.spans));
    }
  }
  shared_predicates();
  {
    auto chain = u::compile(R"(^((\w+)) +(\w+)!(\w*)$)");
    assert(chain);
    auto hit = chain->search("Привет κόσμος!");
    assert(hit && hit[1] == "Привет" && hit[2] == "Привет" &&
           hit[3] == "κόσμος" && hit[4] == "");
    check_range(*chain, "Привет κόσμος!");
    check_range(*chain, "Привет κόσμος!λβ");
    auto simple = u::compile(R"(^(\w+) +(\w+)!(\w*))");
    assert(simple);
    // A partial packet must stop before the first invalid pair.
    for (int n = 1; n <= 13; ++n) {
      std::string word;
      for (int i = 0; i < n; ++i) word += i % 2 ? "Я" : "я";
      auto text = word + " два!три";
      auto m = simple->match(text);
      assert(m && m[1] == word && m[2] == "два" && m[3] == "три");
      check_range(*simple, text);
      for (int i = 0; i < 2 * n; ++i) {
        auto bad = text;
        bad[i] = char(0xff);
        assert(!simple->match(bad) && !simple->find_all(bad).count());
      }
    }
    check_range(*simple, "Один два!три");
    check_range(*simple, "аа\xd0!а");
  }
  // An absolute counted run must consume every scalar, even in prefix
  // and range APIs. Continuation bytes alone cannot establish a match.
  auto check_whole = [](const auto& re, std::string_view input, bool ok) {
    assert(re && re->test(input) == ok && re->contains(input) == ok);
    assert(bool(re->match(input)) == ok && bool(re->prefix(input)) == ok);
    assert(bool(re->search(input)) == ok && !re->search(input, 1));
    assert(re->find_all(input).count() == size_t(ok));
    size_t seen = 0;
    for (auto m : re->find_all(input)) {
      assert(m.view() == input);
      ++seen;
    }
    assert(seen == size_t(ok));
  };
  auto scalar_run = u::compile(R"(^.{1,3}$)");
  for (auto s : {"猫", "🦊🦊🦊", "aβ猫"}) check_whole(scalar_run, s, true);
  for (auto s : {"", "aβ猫!", "a\nb", "a\xff", "\x80"})
    check_whole(scalar_run, s, false);
  check_whole(u::compile(R"(^\w{1}$)"), "β", true);
  auto bytes_run = u::bytes::compile(R"(^\w{16,30}$)");
  for (auto n : {15, 16, 17, 29, 30, 31}) {
    auto s = std::string(n, 'A');
    check_whole(bytes_run, s, n >= 16 && n <= 30);
    s[n / 2] = '!';
    check_whole(bytes_run, s, false);
  }
  assert(u::bytes::compile(R"((?m)^a{2}$)")->search("!\naa\n!"));
  assert(u::bytes::compile(R"(^(a{2})$)")->match("aa")[1] == "aa");
  assert(!u::bytes::compile(R"(^a{16382}$)"));

  // Interleaved, overlapping and adjacent ranges share a transition.
  auto either = u::compile(R"((?:\p{Lowercase}|\p{Uppercase})+)");
  auto overlap = u::compile(R"((?:[a-fα-ζ]|[e-zδ-ω])+)");
  assert(either && either->test("QaЖω𐐀") && !either->test("Qa1"));
  assert(overlap && overlap->test("afgzαζηςω") && !overlap->test("aΩ"));
  assert(overlap->search("!δxω!").view() == "δxω");

  // The cached forms of a property must stay independent across compiles.
  for (int i = 0; i < 2; ++i) {
    auto folded = u::compile(R"((?i)\p{Lu})");
    auto excluded = u::compile(R"((?i)\P{Lu})");
    auto plain = u::compile(R"(\p{Lu})");
    auto negative = u::compile(R"(\P{Lu})");
    assert(folded && excluded && plain && negative);
    for (auto s : {"k", "ſ", "ς", "я"}) {
      assert(folded->test(s) && !excluded->test(s));
      assert(!plain->test(s) && negative->test(s));
    }
    assert(!folded->test("猫") && excluded->test("猫"));
    assert(u::compile(R"((?i)[\P{Lu}k])")->test("K"));
    assert(!u::compile(R"((?i)[\P{Lu}k])")->test("ς"));
  }
  // Ranges spanning the ASCII word boundary, unions and folded exclusions.
  auto all_ascii = u::compile(R"((?i:[\x00-\x7F]))");
  auto alnum_at = u::compile(R"((?i:[[:lower:][:digit:]@]))");
  auto other = u::compile(R"((?i:[[:^lower:]--0-9]))");
  assert(all_ascii && alnum_at && other);
  for (int i = 0; i < 128; ++i) {
    char ch = char(i);
    bool letter = ('A' <= i && i <= 'Z') || ('a' <= i && i <= 'z');
    bool digit = '0' <= i && i <= '9';
    assert(all_ascii->test({&ch, 1}));
    assert(alnum_at->test({&ch, 1}) == (letter || digit || i == '@'));
    assert(other->test({&ch, 1}) == (!letter && !digit));
  }
  for (auto pattern : {R"(\b\w+\b)", R"(\b\w{2,}\b)", R"(\b\w{7,}\b)",
                       R"(\b\w{8,}\b)", R"(^ *(\w+) +(\w+) +(\w+))"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (size_t n : {0, 1, 7, 8, 15, 16, 31, 32, 33, 128}) {
      for (auto suffix : {"a α β", "犬猫 x русский a",
                          "a\x80"
                          "b猫\xff x",
                          " слово!я 123 ", "€😀_я", "a\u0301 b c"}) {
        auto text = std::string(n, 'z') + suffix;
        check_range(*re, text);
      }
    }
  }
  // An ASCII continuation filter must admit non-ASCII candidates and
  // preserve the exact groups when switching back from scalar decoding.
  for (auto pattern : {R"([^,\s](\s*)(?:[-+]+|:=)(\s*))",
                       R"((\p{L})(\s*)(\p{N}+))", R"(\b(\w)( *)(!))"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (size_t n :
         {0, 1, 14, 15, 16, 17, 30, 31, 32, 33, 63, 64, 65, 255, 512}) {
      for (auto tail : {"", "a  + x:=", "猫  + x--", "α ９ x 3", "a\xff+ x !",
                        "x !猫 !", "A + "}) {
        auto text = std::string(n, 'a') + tail;
        check_range(*re, text);
      }
    }
  }
  for (auto pattern :
       {R"(x\p{L}+|\p{N}+)", R"(\b(\p{L}+?)\b)", R"((?m)^\p{L}+$)"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (int round = 0; round < 3; ++round)
      for (auto text : {"xabc 122 xz", "x猫 123", "abc\n123\nz", "x\xff!", ""}) {
        size_t count = 0;
        for ([[maybe_unused]] auto m : re->find_all(text)) ++count;
        assert(re->find_all(text).count() == count);
      }
  }
  // A non-ASCII lead or an ASCII member at any lane must stop the skip.
  {
    auto re = u::compile(R"(\p{Sm})");
    assert(re);
    for (size_t lane = 0; lane < 130; ++lane) {
      auto text = std::string(lane, 'a') + "≤+" + std::string(129, 'b');
      auto range = re->find_all(text);
      assert(range.count() == 2);
      auto it = range.begin();
      assert(it != range.end() && (*it).view() == "≤");
      ++it;
      assert(it != range.end() && (*it).view() == "+");
      ++it;
      assert(it == range.end());
      text = std::string(lane, 'a') + "+\xff∑" + std::string(129, 'b');
      assert(re->find_all(text).count() == 2);
      check_range(*re, text);
    }
  }
  {
    // A four-scalar block must stop at the first mismatching lead or
    // malformed continuation, including a partial block at either end.
    auto words = u::compile(R"(\b\w+\b)");
    assert(words);
    std::string prefix;
    for (size_t n = 1; n <= 32; ++n) {
      prefix += n % 2 ? "Ж" : "я";
      for (auto gap : {"!", "\xd0!", "\xd1\xff", "∑"}) {
        auto text = prefix + gap + prefix;
        assert(words->search(text).view() == prefix);
        assert(words->find_all(text).count() == 2);
        check_range(*words, text);
      }
    }
    // Cross every lane with a non-letter or an invalid two-byte encoding.
    auto bounded = u::compile(R"(\pL{8,13})");
    assert(bounded);
    std::string mixed = "αЯéβЖçδελΩЙéμ";
    for (size_t i = 0; i <= 13; ++i) {
      for (auto gap : {"\xc0\x81", "\xc1\x81", "\xd0!", "\xe0\x80", "©", "!"}) {
        auto text = mixed.substr(0, 2 * i) + gap + mixed;
        auto m = bounded->search(text);
        assert(m && m.view().size() == (i < 8 ? mixed.size() : 2 * i));
        assert(m.view().data() ==
               text.data() + (i < 8 ? text.size() - mixed.size() : 0));
        check_range(*bounded, text);
      }
    }
    // A direct two-byte run must stop at the winning capture's width.
    // Exercise both the four-scalar batches and the scalar tail.
    constexpr auto ordered = R"((\pL{9})|(\pL{8})|(\pL{7})|(\pL{6})|(\pL{5}))";
    auto widths = u::compile(ordered);
    assert(widths);
    ScalarOracle ordered_plan(ordered);
    for (size_t n = 0; n <= 10; ++n) {
      for (auto gap : {"a", "猫", "𠀀", "©", "!", "\xc0\x81", "\xd0!"}) {
        auto text = mixed.substr(0, 2 * n) + gap + mixed;
        for (size_t offset = 0; offset <= 2 * n + 1; ++offset)
          check_search(*widths, ordered_plan, text, offset);
        check_range(*widths, text);
      }
    }
    // Seven two-byte letters followed by an ASCII letter can still match.
    // Only a rejected ASCII byte may discard the preceding short run.
    for (size_t i = 0; i <= 9; ++i) {
      for (auto letter : {""sv, "a"sv, "猫"sv, "𠀀"sv}) {
        auto head = mixed.substr(0, 2 * i);
        head += letter;
        auto text = head + "!" + mixed;
        auto hit = bounded->search(text);
        bool enough = i + !letter.empty() >= 8;
        assert(hit && hit.view() == (enough ? head : mixed));
        assert(hit.view().data() ==
               text.data() + (enough ? 0 : head.size() + 1));
        check_range(*bounded, text);
      }
    }
    // Move the last byte of the minimum window through each encoding.
    // A malformed lead must leave the next possible start intact.
    for (auto pattern : {R"(\pL{17,23})", R"(\pL{32})"}) {
      auto re = u::compile(pattern);
      assert(re);
      ScalarOracle plan(pattern);
      for (auto edge :
           {"α"sv, "猫"sv, "𠀀"sv, "©"sv, "☃"sv, "🦊"sv, "\xff"sv, "\xc1\x80"sv,
            "\xf0\x90\x80"sv, "\x80\x80\x80\x80"sv, "α\x80\x80"sv}) {
        for (size_t prefix : {13, 16, 28, 31}) {
          std::string text(prefix, 'a');
          text += edge;
          text.append(70, 'b');
          for (size_t offset = 0; offset <= 3; ++offset)
            check_search(*re, plan, text, offset);
          check_range(*re, text);
        }
      }
    }
    // U+20000..U+2003F share a full membership word. Check both lanes of
    // the pair, including invalid tails and valid nonmembers in other pages.
    auto letters = u::compile(R"(\p{L}{8,11})");
    assert(letters);
    std::string run;
    for (unsigned i = 0; i < 11; ++i) run += i % 2 ? "𠀀" : "𠀁";
    for (size_t i = 0; i <= 11; ++i) {
      for (auto gap : {"\xf0\xa0\x80!", "\xf0\xa0!\x80", "🦊", "\xf0\xa0"}) {
        auto text = run.substr(0, 4 * i) + gap + run;
        auto m = letters->search(text);
        assert(m && m.view().size() == (i < 8 ? run.size() : 4 * i));
        assert(m.view().data() ==
               text.data() + (i < 8 ? text.size() - run.size() : 0));
        assert(letters->find_all(text).count() == (i < 8 ? 1 : 2));
        check_range(*letters, text);
      }
    }
  }
  // Exercise ASCII batch boundaries, malformed sequences and the return
  // from an ASCII token DFA to Unicode matching.
  for (auto pattern : {R"(\p{L})", "(?s:.)", "[a-z]+", "[a-z]*",
                       "(a+)|(b)|(c)|(d)|(e)|(f)|(g)|(h)|(i)|(猫)"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (size_t n : {0, 1, 63, 64, 65, 129}) {
      auto text = std::string(n, 'a') + "b猫!\xff" + std::string(n, 'i');
      check_range(*re, text);
    }
  }
  {
    auto pair = u::compile("^..$");
    assert(pair && pair->find_all("🌱🌱").count() == 1);
    assert(pair->find_all("🌱🌱a").count() == 0);
    assert(pair->find_all("a").count() == 0);
    assert(u::compile("..")->find_all("🌱🌱a").count() == 1);
  }
  {
    auto re = u::compile("(?:[あ-ん]{1,300}z|あ+)");
    assert(re);
    for (auto text : {"ああいずあ"sv, "ああzあ"sv, "あ\xffあ"sv, "abc"sv}) {
      size_t expected = 0;
      for (auto m : re->find_all(text)) ++expected;
      assert(re->find_all(text).count() == expected);
    }
  }
  {
    auto lines = u::compile("(?m)^.{2,}$");
    auto s = "猫\n\xff!\n猫🦊\n\nabc\n"sv;
    assert(lines && lines->search(s).view() == "猫🦊");
    assert(lines->search(s, s.find("🦊")).view() == "abc");
    assert(lines->find_all(s).count() == 2);
    size_t hits = 0;
    for (auto m : lines->find_all(s)) {
      assert(m.view() == (hits == 0 ? "猫🦊" : "abc"));
      ++hits;
    }
    assert(hits == 2);
    assert(!lines->match(s) && !lines->prefix(s));
    auto kana = u::compile("(?m)^[ぁ-ん]+$");
    assert(kana && kana->find_all("あ\nえz\nあい\n").count() == 2);
    assert(u::compile("(?m)^.*$")->find_all("\n猫\n\xff\n").count() == 3);
    for (size_t n : {0, 1, 31, 32, 33, 63, 64, 65}) {
      auto pad = std::string(n, 'a');
      auto input = pad + "猫\n" + pad + "\xe2\x98\n" + pad +
                   "\xed\xa0\x80\n\n🦊\n" + pad + "Z\n";
      for (auto pattern : {"(?m)^.+$", "(?m)^[^\\n]+$"}) {
        auto nonempty = u::compile(pattern);
        assert(nonempty && nonempty->find_all(input).count() == 3);
        check_range(*nonempty, input);
      }
    }
    assert(u::compile("(?ms)^.+$")->search(s.substr(7)).view() == s.substr(7));
  }
  check_capture_storage([](auto s) { return u::compile(s); }, u::Captures{});
  check_capture_storage([](auto s) { return u::bytes::compile(s); },
                        u::bytes::Captures{});
  // Reusing scratch storage must not change the first valid start offset.
  auto start_re = rexc::compile("");
  assert(start_re->find_all({}).count() == 1);
  assert(rexc::bytes::compile("")->find_all({}).count() == 1);
  rexc::Captures caps;
  auto malformed = "\x80!猫"sv;
  assert(start_re->search(malformed, caps).view().data() ==
         malformed.data() + 1);
  assert(start_re->search(malformed).view().data() == malformed.data() + 1);
  auto [whole, token] = letters.search("!猫β");
  assert(whole == "猫β" && token == whole);
  auto kana = rexc::compile("[ぁ-ん]+", rexc::no_jit);
  assert(kana && kana->jit_status() == rexc::JitStatus::disabled);
  for (auto pattern : {"abc", "[0-9]+", R"(\p{L}+)"}) {
    auto re = rexc::compile(pattern, rexc::no_jit);
    assert(re && re->jit_status() == rexc::JitStatus::disabled);
    assert(re->contains("abc123猫"));
    assert((re->jit_status() != rexc::JitStatus::ready) &&
           rexc::diagnostics::code_size(*re) == 0);
  }
  auto bad = rexc::compile("[", rexc::no_jit);
  assert(!bad && bad.error().offset == rexc::compile("[").error().offset);
  assert(kana->search("かな", 1).view() == "な");
  assert(kana->find_all("あ!い!う").count() == 3);
  assert(!kana->contains("\xed\xa0\x80"));
  assert(rexc::compile("a|")->find_all("猫").count() == 2);
  assert(rexc::bytes::compile("a|")->find_all("猫").count() == 4);
  assert(rexc::compile(R"(\w+)")->contains("!猫!"));
  assert(!rexc::bytes::compile(R"(\w+)")->contains("!猫!"));
  compare_static<"[0-9]+">();
  compare_static<"[Α-ω]+">();
  compare_static<"[ぁ-ん]+">();
  assert(letters.find_all("!猫 β").count() == 2);
  assert(u::compile("")->find_all("猫β").count() == 3);
  assert(u::compile("a+")->find_all("").count() == 0);
  compare_static<R"(\pL{2})">();
  compare_static<R"(^\w{3}$)">();
  compare_static<R"((\w+)@(\w+))">();
  {
    auto boundary = u::compile(R"(^(\S{8})(\S)\b)");
    for (auto s : {"abcdefghx "sv, "δδδδδδδδδ."sv, "aa aaaaaa!"sv,
                   "猫猫猫猫猫猫猫猫猫!"sv}) {
      auto expected = boundary->search(s);
      size_t hits = 0;
      for (const auto& m : boundary->find_all(s)) {
        ++hits;
        assert(m[1] == expected[1] && m[2] == expected[2]);
      }
      assert(hits == size_t(bool(expected)));
    }
  }
  {
    auto words = u::compile(R"(\b\w{16,}\b)");
    for (size_t i = 0; i < 64; ++i) {
      auto text = std::string(i, ' ') + "猫" + std::string(15, 'a') + " " +
                  std::string(17, 'b') + "\r\n" + std::string(15, 'c') + "\n" +
                  std::string(15, 'd') + "δ";
      assert(rebar::matching_lines(*words, text) == 2);
      assert(words->search(text).view() ==
             std::string("猫") + std::string(15, 'a'));
      assert(words->search(text, i + 3).view() == std::string(17, 'b'));
    }
    auto letters = u::compile(R"(\p{L}{32})");
    for (auto scalar : {"a"sv, "δ"sv, "猫"sv, "𐐀"sv}) {
      std::string run;
      for (int j = 0; j < 32; ++j) run += scalar;
      auto text = run.substr(scalar.size()) + "!" + run + "x";
      auto m = letters->search(text);
      auto fixed = u::regex<R"(\pL{32})">.search(text);
      assert(fixed.view().data() == m.view().data() && fixed.view() == run);
      assert(m.view() == run &&
             m.view().data() == text.data() + run.size() - scalar.size() + 1);
    }
  }
  compare_static<R"(\b(\w+)\b)">();
  compare_static<R"((\p{Greek}+?)|(\pL+)(\d*))">();
  compare_static<R"((?i:[ksа-я]+))">();
  compare_static<R"((?:[\p{L}--a])*)">();
  compare_static<R"((?-u:[\x80-\xff])|猫)">();
  compare_static<R"((\d+)|(\s+)|(.))">();
  compare_static<R"((?x) ( \p{Greek} )+ \b)">();
  compare_static<"">();
  compare_static<"a|">();
  compare_static<"猫|Ё|β">();
  compare_static<R"(\b(cat)\b|\b(dog)\b|\b(a)\b)">();
  compare_static<R"([a-z][^b]β)">();
  compare_static<R"([\w&&\p{Greek}]{2})">();
  constexpr auto long_fixed = u::regex<R"([ab][^x]{80}Z)">;
  auto long_text = std::string(82, 'a') + "猫Z";
  assert(long_fixed.search(long_text).view() ==
         std::string_view(long_text).substr(2));
  for (auto pat : {R"(\b(?:([\w&&\p{Cyrillic}]{2})|([\w&&\p{Cyrillic}]{3}))\b)",
                   R"(\b(?:([a-z]{2})|([a-z]{2})|([a-z]{3}))\b)",
                   R"(\b(?:([a-z]{2})|([0-9]{2}))\b)", R"(\b([a-z!]{2})\b)",
                   R"(((a)?(b|bc)(c?)()(d+)(e)?(f)(g)?(h*)(i))?)",
                   R"(((a)?(b|bc)(c?)()(d+)(e)?(f)(g)?(h*)(i)))",
                   R"((a)(b)(c)(d)(e)(f)(g)(h)(i)(j)(k)(l)(m)(n)(o))"}) {
    auto re = u::compile(pat);
    assert(re);
    for (auto text :
         {std::string("abcdfi bcdefghi abcdefghijklmno"), std::string("猫bcdfi"),
          std::string("яд abc яяя aяд яяя1 12 ab b! ab! αβ яд"),
          std::string(230, '!') + "abcdefghi",
          std::string(260, '!') + "bcdfi"}) {
      size_t pos = 0;
      for (const auto& m : re->find_all(text)) {
        auto expected = re->search(text, pos);
        assert(expected);
        for (size_t i = 0; i <= re->capture_count(); ++i) {
          assert(m[i] == expected[i]);
          if (m[i]) {
            assert(m[i]->data() == expected[i]->data());
          }
        }
        assert(m[0]);
        pos = m.view().data() - text.data() + m.view().size() + m.view().empty();
      }
      assert(pos > text.size() || !re->search(text, pos));
    }
  }

  {
    auto long_words = u::compile(R"(\b\w{24,}\b)");
    for (size_t pad = 0; pad < 65; ++pad) {
      for (size_t n : {23, 24, 25}) {
        auto subject = std::string(pad, ' ') + std::string(n, 'w');
        assert(long_words->contains(subject) == (n >= 24));
        subject += "я";
        assert(long_words->contains(subject));
        subject.append(64 - pad, '\t');
        assert(long_words->contains(subject));
      }
    }
    auto alternatives = u::compile("((a)(b)(c)(d)|(w)(x)(y)(z))");
    int branch = 0;
    for (auto match : alternatives->find_all("abcd wxyz")) {
      assert(!match[10] && !match[15] && !match[16]);
      for (unsigned i = 2; i <= 9; ++i)
        assert(bool(match[i]) == (i < 6 ? branch == 0 : branch == 1));
      ++branch;
    }
    assert(branch == 2);
    auto words = u::compile(R"(^ *(\w+) +(\w+) +(\w+))");
    auto m = words->search("  Абвгдежз ищу λμ ");
    assert(m && m[1] == "Абвгдежз" && m[2] == "ищу" && m[3] == "λμ");
    auto fields = u::compile(R"(^(\S{8})(\S)\b)");
    assert(fields->search("абвгдежзи ")[2] == "и");
    assert(!fields->search("абвг дежзи "));
    auto greek = u::compile(R"(\p{Greek}+)");
    std::string text;
    for (int i = 0; i < 32; ++i) text += "😀";
    text += "ΑΒ";
    assert(greek->search(text).view() == "ΑΒ");
    for (size_t n = 0; n < 65; ++n) {
      auto mixed = std::string(n, 'a') + "Ω" + text + "γ" + text + "δ";
      assert(greek->find_all(mixed).count() == 3);
      auto words = u::compile(R"([α-ω]+)");
      assert(words && words->find_all(mixed).count() == 2);
    }
  }
  {
    auto r = u::compile(R"(\pL{32,40})");
    std::string word;
    for (int i = 0; i < 40; ++i) word += "猫";
    assert(r && r->match(word) && !r->match(word + "X"));
    assert(!r->prefix(word.substr(0, 31 * 3)));
    assert(r->prefix(word + "X").view() == word);
    assert(r->search("!" + word + "!").view() == word);
    assert(!u::compile(R"(\pL{1,16384})"));
    word.clear();
    for (int i = 0; i < 20; ++i) word += "яλ";
    assert(r->search("!" + word + "!").view() == word);
    word.replace(30, 2, "!");
    assert(!r->search(word));
    auto chain = u::compile(R"(^(?<one>\w+) +(\w+))");
    auto names = chain->find_all("東京 Женева");
    auto hit = *names.begin();
    assert(hit["one"] == "東京" && hit[2] == "Женева");
    auto plain = u::compile(R"(^(\w+) +(\w+))");
    auto copied = *plain->find_all("aяλ z").begin();
    assert(copied[1] == "aяλ" && copied[2] == "z" && !copied[3]);
  }

  // A rejected ASCII suffix can start the next match or occur inside
  // it. Only the contiguous predicates that exclude it justify a skip.
  for (int n : {1, 13, 23, 80, 126}) {
    auto width = "{" + std::to_string(n) + "}";
    auto body = std::string(n, 'a');
    auto re = u::compile("[ax][^u-z]" + width + "x");
    assert(re);
    auto hit = "x" + body + "x";
    auto text = std::string(n * 3, 'x') + hit;
    assert(re->search(text).view() == hit);
    std::string wide = "x";
    for (int j = 0; j < n; ++j) wide += "猫";
    wide += 'x';
    assert(re->search(std::string(n * 2, 'x') + wide).view() == wide);
    // Dense false tails followed by a real match at varying byte offsets.
    // A tail may also be the first scalar of the successful match.
    for (auto unit : {"x"sv, "ax"sv, "猫x"sv}) {
      if (n == 1 && unit != "x") continue;  // xax and x猫x already match.
      std::string prefix;
      while (prefix.size() < 12 * size_t(n + 2)) prefix += unit;
      for (size_t offset = 0; offset < 8; ++offset) {
        auto input = prefix + std::string(offset, 'u') + wide;
        auto m = re->search(input, offset);
        assert(m && m.view() == wide);
        assert(m.view().data() == input.data() + prefix.size() + offset);
        assert(re->find_all(input).count() == 1);
      }
    }
    // Repeated invalid ASCII neighbors can straddle a packet boundary.
    // A multibyte predecessor at the next marker must still be checked.
    for (int pad = 0; pad < 32; ++pad) {
      std::string prefix = body + "ux" + std::string(pad, 'u');
      for (int i = 0; i < 40; ++i) prefix += "猫ux";
      auto input = prefix + wide;
      auto match = re->search(input);
      assert(match && match.view() == wide);
      assert(match.view().data() == input.data() + prefix.size());
      assert(re->find_all(input).count() == 1);
    }
    check_range(*re, text + "\xff" + wide + hit);
    std::string block;
    for (size_t j = 1; j <= 17; ++j) {
      block += wide;
      assert(re->find_all(block).count() == j);
    }
    // A partial final batch may end inside a UTF-8 scalar. A failed copy
    // must leave the next narrower match available for a fresh search.
    for (size_t copies : {5, 7, 11, 15}) {
      auto prefix = block.substr(0, copies * wide.size());
      check_range(*re, prefix + wide.substr(0, wide.size() / 2));
      check_range(*re, prefix + hit + wide);
    }
    // Break a repeated block, then resume at a different scalar width.
    auto broken = wide;
    broken[1] = '\xff';
    auto mixed = block + broken + hit + hit + wide;
    assert(re->find_all(mixed).count() == 20);
    check_range(*re, mixed);
    for (int j : {0, n / 2, n - 1}) {
      auto mixed = std::string(64, '!') + hit;
      mixed.replace(65 + j, 1, "猫");
      assert(re->search(mixed).view() == mixed.substr(64));
      mixed.replace(65 + j, 3, "u");
      assert(!re->search(mixed));
      assert(re->search(mixed + hit).view() == hit);
    }
    auto overlap = u::compile("[a-q][a-x]" + width + "x");
    assert(overlap);
    assert(overlap->search(std::string(200, 'x') + "a" + std::string(n + 1, 'x'))
               .view()
               .size() == size_t(n + 2));
  }

  // The same pair may have different endpoints depending on the next
  // scalar and the priority of shorter alternatives.
  for (auto pat : {R"(abc|ab|\p{Any})", R"(abc|a|ab|\p{Any})",
                   R"(ab|abc|\p{Any})", R"((\r\n)|([a-z]\p{M}*)|\p{Any})"}) {
    auto re = u::compile(pat);
    assert(re);
    std::string text;
    while (text.size() < 4096)
      text += "abxabcab\r\na\xcc\x81!a\xcc\x81\xcc\x81\xff";
    check_range(*re, text + "ab");
    check_range(*re, text + "ab\xff");
  }

  for (auto pat : {R"(\r\n|[a-z]\p{M}*|\p{Any})", R"(ab|a|\p{Any})",
                   R"(\p{L}\p{L}|\p{Any})"}) {
    rexc::unicode::impl::Plan p(pat);
    assert(p.singles);
    auto re = u::compile(pat);
    for (auto input : {"ab", "ab", "猫犬ab!a\xcc\x81", "a\xff", "\r\nab"})
      check_range(*re, input);
    std::string text(4100, 'x');
    text += "\r\n猫犬ab!a\xcc\x81\xff🦊a";
    check_range(*re, text);
  }

  // After several proven single scalars, resume at the first ambiguous
  // head, even when its lookahead is malformed or ends the input.
  {
    auto re = u::compile(R"((\p{L}\p{M}+)|\p{Any})");
    assert(re);
    std::string text;
    for (int i = 0; i < 512; ++i) text += "Ж猫𐐀";
    assert(re->find_all(text).count() == 3 * 512);
    check_range(*re, text + "\u0301\u0302" + std::string(65, 'a') + text);
    check_range(*re, text + "\xff" + text + "\xe2\x82");
    check_range(*re, text + "猫\u0301");
  }

  // An ASCII byte just before a packet boundary may start a longer
  // match with the next scalar. Check both ASCII and multibyte tails.
  {
    auto pairs = u::compile(R"((\r\n)|(a\p{M})|\p{Any})");
    assert(pairs);
    for (size_t n : {31, 32, 33, 127, 128, 129, 4095, 4096, 4097}) {
      std::string pad(n, 'x');
      check_range(*pairs, pad);
      check_range(*pairs, pad + "\r\n" + pad);
      pad.back() = 'a';
      check_range(*pairs, pad + "\xcc\x81" + pad);
      check_range(*pairs, pad + "\xff");
    }
  }

  // A universal fallback can also follow matches of arbitrary length.
  // Exercise the first and subsequent traversals across both size cutoffs.
  auto clusters = u::compile(R"((a\p{M}*)|(👩‍💻)|(\r\n)|\p{Any})");
  assert(clusters);
  for (auto n : {255, 256, 257, 4095, 4096, 4097}) {
    std::string text(n, 'x');
    text.replace(43, 11, "👩‍💻");
    text.replace(79, 2, "\r\n");
    text[100] = 'a';
    for (int i = 101; i < 201; i += 2) text.replace(i, 2, "\xcc\x81");
    auto matches = clusters->find_all(text);
    assert(matches.count() == text.size() - 111);
    check_range(*clusters, text);
    check_range(*clusters, text + "\xff");
  }
  // A long speculative branch can lose to a shorter match many times.
  auto replay = u::compile(R"(a+z|\p{Any})");
  assert(replay);
  std::string near(300, 'a');
  assert(replay->find_all(near).count() == near.size());
  check_range(*replay, near);

  // Calling count first must not consume an iterator or leave a cursor
  // shared by later traversals. Exercise both sides of the ASCII batch cutoff.
  for (size_t n : {4095, 4096, 4097}) {
    std::string input(n, 'x');
    input.replace(31, 2, "ab");
    auto range = u::compile(R"((ab)|(x)|\p{Any})")->find_all(input);
    assert(range.count() == n - 1);
    auto first = range.begin();
    auto other = first;
    for (int i = 0; i < 31; ++i) ++first;
    assert((*first)[1] == "ab" && (*first).view().data() == input.data() + 31);
    assert(range.count() == n - 1);
    assert((*other)[2] == "x" && (*other).view().data() == input.data());
    assert(std::ranges::distance(range) == std::ptrdiff_t(n - 1));
  }
  // The lookahead byte of a long ASCII batch may start a longer match.
  for (size_t seam : {31, 32, 63, 64, 95, 96, 126, 127, 128}) {
    std::string input(4096, 'x');
    input.replace(seam, 2, "ab");
    auto re = u::compile(R"((ab)|(x)|\p{Any})");
    auto range = re->find_all(input);
    assert(range.count() == input.size() - 1);
    auto it = range.begin();
    for (size_t i = 0; i < seam; ++i) ++it;
    assert((*it)[1] == "ab" && (*it).view().data() == input.data() + seam);
    assert(std::ranges::distance(range) == std::ptrdiff_t(input.size() - 1));
  }
  // An ASCII head may extend only before a non-ASCII scalar. The
  // rejected lane is lookahead for its predecessor, even many blocks
  // into a count. Also cover a real ASCII exception and malformed UTF-8.
  for (auto pattern : {R"((x猫)|\p{Any})", R"((x猫)|(xy)|\p{Any})",
                       R"((x猫)|(xy)|(za)|\p{Any})"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (size_t seam : {15, 16, 31, 32, 63, 64, 127, 128, 255, 256, 511, 512}) {
      for (auto tail : {"猫"sv, "y"sv, "za"sv, "\xe7\x8c"sv, "\xff"sv, ""sv}) {
        std::string text(seam, 'x');
        text += tail;
        text.append(270, 'x');
        text += "猫";
        check_range(*re, text);
        check_range(*re, std::string_view(text).substr(0, seam + tail.size()));
      }
    }
  }
  check_range(*u::compile("^"), "猫");
  check_range(*u::compile(R"(^ *(\w+) +(\w+) +(\w+))"), "  один два три");
  check_range(*u::compile(R"(\p{L}*?)"), "猫☀β");

  // A copied result owns its capture metadata even after the range dies.
  {
    std::string text = "ab" + std::string(4096, 'x') + "猫";
    auto re = u::compile(R"((?<pair>ab)|(x)|\p{Any})");
    assert(re);
    check_range(*re, text);
    // A two-byte alternative can start on either side of the lookahead lane.
    for (size_t at : {30, 31, 32, 61, 62, 63}) {
      std::string seam(4096, 'x');
      seam.replace(at, 2, "ab");
      check_range(*re, seam);
    }
    auto saved = [&] {
      auto range = u::compile(R"((?<pair>ab)|(x)|\p{Any})")->find_all(text);
      auto it = range.begin();
      auto first = *it;
      ++it;
      assert(!(*it)[1] && (*it)[2] == "x");
      return first;
    }();
    assert(saved["pair"] == "ab" && !saved[2] && saved[0] == "ab");
  }
  // Compare every slot, including empty captures and byte offsets, against
  // the unfiltered scalar machine on valid and malformed subjects.
  for (auto pattern :
       {R"(\b\w+\b)", R"(\b\w{3,}\b)", R"(^ *(\w+) +(\w+) +(\w+))",
        R"(^(\S{2})(\S)\b)", R"(^(\w+)(\w+))", R"(\b\w+\s+мир\s+\w+\b)",
        R"(\w+\s+猫猫!? )", R"([^,\s](\s*)[-+]+(\s*))", R"(^(\w*)\b)",
        R"(^(\s*)#!(.*))", R"((\s*)\b(?:abc|ab|word|bb)\b(\s*))",
        R"(([! ]*)\b(?:abc|ab|word|bb)\b([? ]*))"}) {
    ScalarOracle plan(pattern);
    auto re = u::compile(pattern);
    assert(re);
    for (std::string_view s : {"абвгдежзий мир !",
                               "абв\xd0!гдеёж",
                               "  привет мир 東京",
                               "a 猫猫! ",
                               "a 猫猫, b 猫猫 ",
                               "abc bb word",
                               "abc猫 bb",
                               "猫abc!abc??",
                               "🙂\u2003word\u3000ab",
                               "  abc\xff bb",
                               "a\xcc\x81 b c",
                               "猫 猫 猫",
                               "🦊ab!",
                               "a  +  b --",
                               " a 𝛼 +",
                               "  #!猫",
                               " #",
                               "aa",
                               "",
                               "  "}) {
      using namespace rexc::detail;
      auto check = [&](Mode mode, size_t offset, const auto& m) {
        std::vector<size_t> scratch;
        Capture slots[inline_slots]{};
        LargePlan::threads(plan.program, s, mode, offset, slots, scratch,
                           rexc::unicode::impl::Cursor{plan.alphabet});
        for (size_t k = 0; k < plan.program.names.size(); ++k) {
          assert(m[k] == slots[k]);
          if (m[k]) assert(m[k]->data() == slots[k]->data());
        }
      };
      assert(re->contains(s) == bool(re->search(s)));
      check(Mode::full, 0, re->match(s));
      check(Mode::prefix, 0, re->prefix(s));
      for (size_t i = 0; i <= s.size(); ++i)
        check(Mode::search, rexc::utf8::impl::boundary(s, i), re->search(s, i));
      size_t pos = 0;
      for (const auto& m : re->find_all(s)) {
        check(Mode::search, pos, m);
        pos = m.view().data() - s.data() + m.view().size();
      }
      assert(!re->search(s, pos));
    }
  }
  for (auto pattern :
       {R"(/// \p{L} )", R"(猫[ぁ-ん])", R"(\w{50,70})", R"(\b(猫|word)+\b)",
        R"((?m)^\p{L}+$)", R"((\p{L}+)#(\d+))"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (auto s : {"", "猫あ猫い", "/// 猫 /// a ",
                   "a\xff"
                   "b",
                   "猫#１２", "a\n猫\n"}) {
      assert(re->contains(s) == bool(re->search(s)));
      check_range(*re, s);
    }
  }
  assert(rexc::unicode::impl::Plan(R"(^ *(\w+) +(\w+) +(\w+))").chain);
  assert(!rexc::unicode::impl::Plan(R"(^(\w+)(\w+))").chain);
  assert(rexc::unicode::impl::Plan(R"((\s*)\b(?:abc|ab|word|bb)\b(\s*))")
             .padded.words);
  {
    auto words = u::compile(R"(\b(if)\b|\b(else)\b|\b(_x)\b|\b(A1)\b)");
    assert(words);
    for (size_t offset = 0; offset <= 64; ++offset) {
      auto text = std::string(offset, '.') +
                  "xif 猫if else猫 _xβ αA1 🦊if! else" + std::string(40, '.');
      auto match = words->search(text, offset + 1);
      assert(match && match[1] == "if" &&
             match.view().data() == text.data() + text.find("if!"));
      assert(words->find_all(text).count() == 2);
      check_range(*words, text);
    }
  }
  {
    auto keywords =
        u::compile(R"((?<left>\s*)\b(?:abc|ab|word|bb)\b(?<right>\s*))");
    assert(keywords);
    check_range(*keywords, "ab \t abc!猫bb\n word \xff bb");
    auto matches = keywords->find_all("\t ab  word\nabc");
    auto it = matches.begin();
    auto first = *it;
    ++it;
    assert((*it)["left"] == "" && (*it)["right"] == "\n");
    assert(first["left"] == "\t " && first["right"] == "  ");
  }
  {
    // Exercise both halves of the ASCII save mask. A later occurrence
    // replaces the previous value of the final pair of capture slots.
    auto many =
        u::compile(R"((\p{L})(b)(c)(d)(e)(f)(g)(h)(i)(j)(k)(l)(m)(n)([x-z])+)");
    constexpr auto text = "abcdefghijklmnxyz abcdefghijklmnxy"sv;
    assert(many && many->capture_count() == 15);
    check_range(*many, text);
    auto range = many->find_all(text);
    auto it = range.begin();
    assert(it != range.end() && (*it)[15] == "z");
    ++it;
    assert(it != range.end() && (*it)[15] == "y");
  }
  {
    // A full ASCII block can include NUL and newlines. Test every exit
    // lane with a class that accepts all ASCII and a narrower one.
    for (auto pattern : {R"((?s).*)", R"([^\n]+)", R"(\pL+)"}) {
      auto re = u::compile(pattern);
      assert(re);
      ScalarOracle oracle(pattern);
      for (size_t lane = 0; lane <= 64; ++lane) {
        for (auto gap : {"\0"sv, "\n"sv, "π"sv, "\xf4\x90\x80\x80"sv}) {
          std::string text(64 + lane, 'a');
          text += gap;
          text.append(65, 'b');
          check_search(*re, oracle, text);
          check_range(*re, text);
        }
      }
    }
  }
  {
    auto any = u::compile(R"((?s:.)+)");
    auto plane = u::compile(R"([\x{10000}-\x{10ffff}]+)");
    auto pair = "\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"sv;
    assert(any && plane && any->search(pair).view() == pair &&
           plane->search(pair).view() == pair);
    for (auto bad : {"\xf0\x8f\xbf\xbf"sv, "\xf4\x90\x80\x80"sv,
                     "\xf0\x90\x80!"sv, "\xf2\x80!\x80"sv, "\xf1\x80"sv}) {
      auto text = std::string(pair) + "🦊" + std::string(bad) + "猫🦊";
      for (auto re : {&*any, &*plane}) {
        assert(re->search(text).view().size() == 12);
        check_range(*re, text);
      }
    }

    // Every supplementary scalar is accepted. The count and the run
    // scanner must both stop bulk validation at overlong or invalid input.
    auto single = u::compile(R"([\x{10000}-\x{10ffff}])");
    assert(single);
    ScalarOracle oracle(R"([\x{10000}-\x{10ffff}]+)");
    std::string block;
    for (int i = 0; i < 12; ++i) block += pair;
    for (size_t lane = 0; lane <= 16; ++lane) {
      for (auto bytes :
           {"\xf0\x8f\xbf\xbf"sv, "\xf4\x90\x80\x80"sv, "\xf5\x80\x80\x80"sv,
            "\xf2\x80!\x80"sv, "\xf3\x80\xbf!"sv, "\xf1\x7f\x80\x80"sv,
            "\xf1\x80\x80\x80"sv, "猫"sv, "!"sv}) {
        auto text = block;
        text.replace(lane * 4, 4, bytes);
        check_search(*plane, oracle, text);
        check_range(*single, text);
      }
    }
    for (size_t n = 0; n <= block.size(); ++n) {
      auto tail = std::string_view(block).substr(0, n);
      check_search(*plane, oracle, tail);
      assert(single->find_all(tail).count() == n / 4);
    }
  }

  // Bulk counts must stop at the same scalar as iteration, including
  // partial membership pages and a malformed byte in any packet lane.
  for (auto pattern : {R"((?s:.))", R"(\pL)", R"([\x{10000}-\x{10041}])",
                       R"((?s:.){8,13})", R"(\pL{8,13})"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (auto part : {"αβγδεζηθ"sv, "𐀀𐀁𐀂𐀃𐀄𐀅𐀆𐀇"sv}) {
      auto text = std::string(part) + std::string(part) + "𐁀𐁁𐁂!猫";
      check_range(*re, text);
      for (size_t i = 0; i < part.size(); ++i) {
        check_range(*re, std::string_view(text).substr(0, part.size() + i));
        for (char bad : {'\xc0', '\xc1', '!'}) {
          auto mixed = text;
          mixed[i] = bad;
          check_range(*re, mixed);
        }
      }
    }
  }

  auto words = u::compile(R"(\b(?P<word>\w+)\b)");
  assert(words && words->capture_count() == 1);
  auto text = "猫 あいう,Привет! á ١٢🙂"sv;
  std::string_view expected[] = {"猫", "あいう", "Привет", "á", "١٢"};
  unsigned n = 0;
  for (auto m : words->find_all(text)) {
    assert(n < 5 && m.view() == expected[n++] && m["word"] == m[1]);
    assert(m[1]->data() == m.view().data());
  }
  assert(n == 5 && !words->search("café", 1));
  auto saved = u::compile(R"((?<g>\p{Greek}+)(\p{Nd})?)")->search("αβ");
  assert(saved && saved["g"] == "αβ" && !saved[2] && !saved[3]);
  assert(u::compile(R"([\pL&&\p{Cyrillic}]+)")->match("Москва"));
  assert(!u::compile(R"([\pL&&\p{Cyrillic}]+)")->match("МоскваA"));
  assert(u::compile(R"([\p{Letter}--a-z]+)")->test("漢Ω"));
  assert(u::compile(R"([\u{10000}-\x{10FFFF}]+)")->test("🦊"));
  assert(u::compile(R"(\p{Extended_Pictographic})")->test("🦊"));
  assert(u::compile(R"(\p{gcb=Extend})")->test("́"));
  assert(u::compile(R"(\P{Lu}+)")->test("ü猫"));
  assert(u::compile(R"(\p{Sm})")->test("∞"));
  assert(u::compile(R"(\d+\s+\w+)")->test("１２　あ"));
  assert(u::compile("(?i:Σσς)Σ")->test("ςΣσΣ"));
  assert(u::compile("(?i:Кот)")->search("КОТ").view() == "КОТ");
  assert(!u::compile("(?i:[^k])")->test("K"));
  assert(u::compile("(?sm)^.\n.$")->search("α\nβ").view() == "α\nβ");
  assert(u::compile("(?x) a # ignored\n b")->test("ab"));
  assert(u::compile("(?i)k")->test("K"));
  assert(!u::compile(R"(\p{Bogus})") && !u::compile(R"([a-\d])"));
  for (auto p : {R"(\u{D800})", R"(\x{110000})", R"(\p{)", R"(\1)", "[", "*",
                 "(?=a)", "\xff"})
    assert(!u::compile(p));
  for (auto pattern : {"(?i)Шерлок Холмс", "(?i)ABK", "(?i)фАa", "(?i)βΓΘ",
                       "(?i:аБв)[^!]", "[xy]ab[猫犬]", "(?i)faß", "(?i)K."}) {
    auto re = u::compile(pattern);
    ScalarOracle plan(pattern);
    for (auto input :
         {"..шЕРЛОК хОЛМС", "abKABk", "!βγθ", "xxФаA", "абв猫", "yab犬", "FAẞ",
          "\xff"
          "faß",
          "Kx", "Шерлок Хо"}) {
      check_search(*re, plan, input);
    }
  }
  for (auto pattern : {R"(\b\w+\b)",
                       R"(\b\w{8,}\b)",
                       R"(\b\w{2,}\b)",
                       R"((\pL{4})|(\pL{3})|(\pL{2})|(\pL{1}))",
                       R"((\pL{4})|(\d{3})|(\pL{2}))",
                       R"(\pL{1,4})",
                       R"(\pL{0,3})",
                       R"((?:\pL|\d|\s|[!]){2,3})",
                       R"(\b((?:a|ab)+?)(b*)\b)",
                       R"(([^,\s])(\s*)(?:[+*/]+|:=)(\s*))",
                       R"((a*)(b|bb)(b?))",
                       R"((\s*)(# [aA][bB]))",
                       R"(\pL+ab\pL+|\pL+ba\pL+)",
                       R"(\w{2}\s\w{3})",
                       R"(\b(a)\b|\b(abc)\b|\b(bb)\b)",
                       R"((\pL+)|(b+)|(c+)|(d+)|(e+)|(f+)|(g+)|(h+)|(i+))",
                       R"((?i)Джон|Ирен|Шерлок|профессор)",
                       R"((\pL+)[ \t]+([0-9]+))",
                       R"(^[ \t]*#.*coding)",
                       R"((?:\p{Lowercase}|\p{Uppercase}){4})"}) {
    auto re = u::compile(pattern);
    assert(re);
    ScalarOracle plan(pattern);
    for (size_t i = 0; i < 68; ++i) {
      auto input = std::string(i, '!') + "ab 猫界a ᲁжон Ирен zzabc éabc猫 " +
                   std::string(288, ' ') +
                   " foo bar 123 a bb 漢Kaba \xff"
                   "bb a";
      for (auto offset : {size_t(0), i, i + 4, i + 17, input.size()})
        check_search(*re, plan, input, offset);
    }
  }
  for (auto pattern :
       {R"(\b\w+\b)", R"(\b\w{12,}\b)", R"((?:\d{140}|\s{120}|猫+))", R"(.*)",
        R"(\p{Sm})", R"(\pL)", R"(\pL+)", R"(\pL{3,6})", R"((\pL{2})|(\pL))",
        R"((?s).*)", R"(\pL{0,3})", R"((\w+)(\s+))", "Шерлок Холмс"}) {
    auto re = u::compile(pattern);
    std::string s = std::string(65, 'a') + "猫=+Шерлок Холмс π🙂\xff\xe0!" +
                    std::string(129, ' ') + "x ß ∞";
    for (int i = 0; i < 128; ++i) s += "🦊";
    s += "end Ω\xff";
    check_range(*re, s);
  }
  assert(u::compile(R"((?i:[[:^space:]--a--a--a]))")->test("K"));
  assert(!u::compile(R"((?i:[[:^space:]--a--a--a]))")->test("A"));
  assert(!u::compile(R"((?i:[a-z--a--ab]))")->test("b"));
  for (auto pattern :
       {R"(.*)", R"((?:\d{140}|\s{120}|猫+))", R"(\b\w{12,}\b)"}) {
    auto re = u::compile(pattern);
    std::string s = "猫猫a\n" + std::string(128, ' ') + std::string(142, '1') +
                    "界猫猫\nend";
    check_range(*re, s);
  }
  auto fallback = u::compile(R"(((?:a|aa)+)b)");
  assert(!fallback->search(std::string(4096, 'a')));
  assert(fallback->search(std::string(512, 'a') + "b")[1]->size() == 512);
  {
    auto runs = u::compile(
        R"((\pL{10})|(\pL{9})|(\pL{8})|(\pL{7})|(\pL{6})|(\pL{5})|(\pL{4})|(\pL{3})|(\pL{2})|(\pL{1}))");
    assert(runs && !runs->search("123")[10] && runs->search("!猫!")[10] == "猫");
    assert(!runs->search("123")[9]);
    auto chars = u::compile(R"(\pL)");
    std::string rows;
    for (int i = 0; i < 48; ++i) rows += "☃1";
    rows += "A";
    unsigned count = 0;
    for (const auto& result : chars->find_all(rows)) {
      auto v = result.view();
      ++count;
      assert(v == "A");
    }
    assert(count == 1);
  }
  for (int n : {2, 3, 4, 5, 8, 17, 32, 65, 129}) {
    std::string pattern = "(?i:[";
    for (int i = 0; i < n; ++i) pattern += R"(\pL)";
    auto re = u::compile(pattern + R"(\p{Nd}!]))");
    assert(re && re->test("Ω") && re->test("９") && re->test("!") &&
           !re->test("-"));
  }
  auto dot = u::compile(".");
  assert(dot->search("猫🦊", 1).view() == "🦊");
  assert(dot->search("\xff猫").view() == "猫" && !dot->test("\xff"));
  assert(
      !u::compile("a.b")->match("a\xff"
                                "b"));
  n = 0;
  auto empty = u::compile("");
  for (auto m : empty->find_all("é猫")) {
    assert(m.view().empty());
    ++n;
  }
  assert(n == 3);

  auto bytes = u::compile(R"((?-u:[\x80-\xff]))");
  assert(bytes && bytes->search("é", 1).view() == "\xa9");
  n = 0;
  for (auto m : bytes->find_all("猫é")) {
    assert(m.view().size() == 1);
    ++n;
  }
  assert(n == 5);
  auto mixed = u::compile(R"((.)(?-u:[\xC3])(?-u:[\xA9])(猫))");
  auto hit = mixed->match("🦊é猫");
  assert(hit && hit[1] == "🦊" && hit[2] == "猫");
  // Only a compulsory raw predicate can reject a mixed expression.
  // A scalar consumes at least one byte, including at a nonzero start.
  for (auto pattern :
       {R"((?<head>[a-z]{33,})(?-u:[\x80-\xff]))", R"([a-z]{33,45}?(?-u:[!]))",
        R"([a-z]{33,}(?:(?-u:[!])|x))"}) {
    auto re = u::compile(pattern);
    assert(re);
    for (size_t n : {32, 33, 34, 45, 100}) {
      auto text = "é!" + std::string(n, 'a');
      check_range(*re, text);
      for (auto end : {"!", "x", "é", "\xff"})
        check_range(*re, text + end + text + end);
    }
  }
  // A compulsory raw byte can occur in any lane, including an overlap
  // between the final full packet and the end of a nonzero substring.
  for (bool low : {false, true}) {
    auto re = u::compile(low ? R"(a{3,}(?-u:[\x00-\x29]))"
                             : R"(a{3,}(?-u:[\x80-\xff]))");
    assert(re);
    for (size_t n : {63, 64, 65, 127, 128, 129}) {
      std::string text(n + 5, 'a');
      text[0] = low ? '!' : char(0x80);
      assert(!re->search(text, 2));
      for (size_t i = 5; i < text.size(); ++i) {
        text[i] = low ? (i % 2 ? ')' : '\0') : char(i % 2 ? 0x80 : 0xff);
        auto m = re->search(text, 2);
        assert(m && m.view().data() == text.data() + 2 &&
               m.view().size() == i - 1);
        text[i] = 'a';
      }
    }
  }
  auto raw_tail = u::compile(R"((?<head>猫{2,})(?-u:[!]))");
  assert(raw_tail && !raw_tail->contains("!猫猫"));
  assert(raw_tail->search("!!猫猫猫!", 2)["head"] == "猫猫猫");
  assert(raw_tail->find_all("!猫猫!猫猫!").count() == 2);
  assert(u::compile(R"((.|(?-u:.)))")->search("猫").view() == "猫");
  assert(u::compile(R"(((?-u:.)|.))")->search("猫").view() == "\xe7");

  assert(u::compile(R"(\pL{3})")->search("あ#АいБ猫").view() == "АいБ");
  assert(u::compile(R"(\d+)")->search("猫１２3#").view() == "１２3");
  assert(u::compile(R"(.{2}x)")->search("x猫🦊x").view() == "猫🦊x");
  assert(!u::compile(R"(.{2}x)")->search("猫🦊x", 1));
  assert(u::compile(R"(.{2}[x猫])")->search("猫🦊猫").view() == "猫🦊猫");
}

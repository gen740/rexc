#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <iostream>
#include <iterator>
#include <random>
#include <rexc/rexc.hh>
#include <string>
#include <string_view>
#include <vector>

#include "../bench/edges/workloads.hh"

namespace {

using namespace rexc::detail;
namespace scalar = rexc::unicode::impl;
using namespace std::literals;

size_t comparisons = 0;

template <rexc::Literal P>
void frozen(std::mt19937& random) {
  constexpr auto re = rexc::regex<P>;
  auto dynamic = rexc::compile(P.view(), rexc::no_jit);
  assert(dynamic);
  Compiler c{P.view(), true};
  scalar::Alphabet a;
  c.parse(&a);
  std::vector<size_t> scratch;
  auto check = [&](View text, size_t from, Mode mode) {
    auto pos = mode == Mode::search ? rexc::utf8::impl::boundary(text, from) : 0;
    Capture want[inline_slots]{};
    LargePlan::threads(c.p, text, mode, pos, want, scratch, scalar::Cursor{a});
    auto hit = [&](const auto& pattern) {
      auto m = mode == Mode::full     ? pattern.match(text)
               : mode == Mode::prefix ? pattern.prefix(text)
                                      : pattern.search(text, from);
      for (size_t i = 0; i < c.p.names.size(); ++i) {
        assert(m[i] == want[i]);
        if (want[i]) assert(m[i]->data() == want[i]->data());
      }
      if (mode == Mode::full) assert(pattern.test(text) == bool(want[0]));
      if (mode == Mode::search && !from)
        assert(pattern.contains(text) == bool(want[0]));
      ++comparisons;
    };
    hit(re);
    hit(*dynamic);
  };
  constexpr View units[] = {"-",
                            " ",
                            "\t",
                            "\n",
                            "_",
                            ":",
                            "::",
                            "…",
                            "東",
                            "語",
                            "あ",
                            "カ",
                            "Δ",
                            "Ω",
                            "á",
                            "３",
                            "०",
                            "2",
                            "x",
                            "xyz",
                            "かな-0123",
                            "龍が飛ぶ",
                            "Ω-山",
                            "x_x",
                            "abc::２３",
                            "☃",
                            "𠮷",
                            "\0"sv,
                            "\xff",
                            "\x80",
                            "\xe0\x80\x80",
                            "\xf4\x90\x80\x80"};
  for (size_t t = 0; t < 96; ++t) {
    std::string input;
    size_t n = t < 32 ? t : 48 + random() % 120;
    for (size_t i = 0; i < n; ++i) input += units[random() % std::size(units)];
    check(input, 0, Mode::full);
    check(input, 0, Mode::prefix);
    check(input, 0, Mode::search);
    check(input, random() % (input.size() + 1), Mode::search);
    auto range = re.find_all(input);
    auto it = range.begin();
    size_t total = 0;
    for (size_t pos = 0;;) {
      Capture want[inline_slots]{};
      LargePlan::threads(c.p, input, Mode::search, pos, want, scratch,
                         scalar::Cursor{a});
      if (!want[0]) break;
      assert(!want[0]->empty() && it != range.end());
      auto m = *it;
      for (size_t j = 0; j < c.p.names.size(); ++j)
        assert(m[j] == want[j] && (!want[j] || m[j]->data() == want[j]->data()));
      pos = match_end(input, *want[0]);
      ++total;
      ++it;
    }
    assert(it == range.end() && range.count() == total);
    assert(dynamic->find_all(input).count() == total);
    ++comparisons;
  }
  for (View unit : {"a", "河", "き", "ω", "𠮷", "Δx東éあ"}) {
    auto head = edges::repeat(unit, 540);
    for (View tail : {"-1234", "-山", "_語", "::٣", "…あ", "あい", " １２３"}) {
      std::string s = head;
      s += tail;
      for (size_t where :
           {size_t(0), size_t(32), size_t(129), head.size() - 2}) {
        auto save = s[where];
        if (where) s[where] = '\xff';
        for (auto mode : {Mode::full, Mode::prefix, Mode::search})
          check(s, 0, mode);
        s[where] = save;
      }
    }
  }
}

// An earlier short hit may already exist when the preferred thread
// tries a long loop. Check lost alternatives, newlines and rejected
// terminal characters with the unaccelerated byte and scalar machines.
template <rexc::Literal P>
void loop_priority(std::mt19937& random) {
  Compiler byte{P.view(), true}, unicode{P.view(), true};
  scalar::Alphabet a;
  byte.parse();
  unicode.parse(&a);
  constexpr auto binary = rexc::bytes::regex<P>;
  constexpr auto text = rexc::regex<P>;
  std::vector<size_t> bank(bank_words(byte.p.code.size(), byte.p.names.size())),
      scratch;
  for (unsigned trial = 0; trial < 96; ++trial) {
    constexpr View prefix[] = {
        "foo", "abc", "foobar", "tag=", "key=", "GET ", "a", "xxfoo"};
    constexpr View middle[] = {"",  "baz",     "b",    "\n",       "ab",
                               "!", "x\nkey=", "\xff", "\xe7\x95", " 301 "};
    constexpr View suffix[] = {"qux",     "baz",      "bz", "!", "b",
                               " 202 OK", " 200 no!", "aa", "z", ""};
    std::string s(prefix[trial % std::size(prefix)]);
    s += middle[random() % std::size(middle)];
    for (size_t n = 256 + random() % 920; n; --n) s += char('d' + random() % 11);
    s += middle[random() % std::size(middle)];
    s += suffix[random() % std::size(suffix)];
    for (auto mode : {Mode::full, Mode::prefix, Mode::search}) {
      size_t from = mode == Mode::search ? trial % 3 : 0;
      Capture bytes_want[inline_slots]{}, scalar_want[inline_slots]{};
      execute(byte.p, s, mode, from, bank.data(), bytes_want);
      auto start = rexc::utf8::impl::boundary(s, from);
      LargePlan::threads(unicode.p, s, mode, start, scalar_want, scratch,
                         scalar::Cursor{a});
      auto check = [&](const auto& re, const auto& want) {
        auto hit = mode == Mode::full     ? re.match(s)
                   : mode == Mode::prefix ? re.prefix(s)
                                          : re.search(s, from);
        for (size_t i = 0; i <= re.capture_count(); ++i) {
          assert(want[i] == hit[i]);
          if (want[i]) assert(want[i]->data() == hit[i]->data());
        }
        ++comparisons;
      };
      check(binary, bytes_want);
      check(text, scalar_want);
    }
  }
}

// The same greedy loop can start after a nonperiodic header. Include
// failures in the final copy, ambiguous exits and multibyte captures.
template <rexc::Literal P, bool Byte = false>
void periodic(View prefix, View body, View suffix) {
  auto re = [] {
    if constexpr (Byte)
      return rexc::bytes::regex<P>;
    else
      return rexc::regex<P>;
  }();
  auto dynamic = [&] {
    if constexpr (Byte)
      return rexc::bytes::compile(P.view());
    else
      return rexc::compile(P.view());
  }();
  assert(dynamic);
  Compiler parser{P.view(), true};
  scalar::Alphabet a;
  if constexpr (Byte)
    parser.parse();
  else
    parser.parse(&a);
  auto& graph = parser.p;
  std::vector<size_t> bank(bank_words(graph.code.size(), graph.names.size())),
      scratch;
  for (size_t n : {0, 1, 2, 3, 5, 19, 127, 1025}) {
    std::string input =
        std::string(prefix) + edges::repeat(body, n) + std::string(suffix);
    auto check = [&] {
      auto text = View(input);
      Capture want[inline_slots]{};
      if constexpr (Byte)
        execute(graph, text, Mode::full, 0, bank.data(), want);
      else
        LargePlan::threads(graph, text, Mode::full, 0, want, scratch,
                           scalar::Cursor{a});
      auto verify = [&](const auto& pattern) {
        auto hit = pattern.match(text);
        assert(pattern.test(text) == bool(hit));
        for (size_t k = 0; k < graph.names.size(); ++k)
          assert(hit[k] == want[k] &&
                 (!want[k] || hit[k]->data() == want[k]->data()));
        ++comparisons;
      };
      verify(re);
      verify(*dynamic);
    };
    check();
    if (input.empty()) continue;
    for (size_t at : {size_t(0), input.size() / 2, input.size() - 1}) {
      input[at] ^= 1;
      check();
      input[at] ^= 1;
    }
  }
}

// Exercise both cached hits and previously unseen columns, including
// truncated scalars at the final table transition.
void wide_transitions() {
  constexpr auto pattern = rexc::Literal{R"((?:\p{sc=Han}+[では][。、])+)"};
  constexpr auto re = rexc::regex<pattern>;
  auto dynamic = rexc::compile(pattern.view());
  Compiler c{pattern.view(), true};
  scalar::Alphabet a;
  c.parse(&a);
  std::vector<size_t> scratch;
  auto check = [&](View input) {
    Capture expected[inline_slots]{};
    LargePlan::threads(c.p, input, Mode::full, 0, expected, scratch,
                       scalar::Cursor{a});
    assert(re.test(input) == bool(expected[0]));
    assert(dynamic->test(input) == bool(expected[0]));
    ++comparisons;
  };
  auto text = edges::repeat("𠮷野は、東京で。", 42);
  check(text);
  for (size_t i = 0; i < text.size(); ++i) check(View(text).substr(0, i));
  for (size_t i : {15, 16, 20, 63, 64, 132, 527, 631, 734}) {
    auto byte = text[i];
    for (int j = 0; j <= 255; ++j) {
      text[i] = char(j);
      check(text);
    }
    text[i] = byte;
  }
  for (View bad : std::initializer_list<View>{"\xe0\x80\xa0", "\xed\xa0\x80",
                                              "\xf4\x90\x80\x80", "\xff", "😀",
                                              "A", "\0"sv}) {
    auto invalid = text;
    invalid.insert(128, bad);
    check(invalid);
  }
}

void keyword_padding() {
  constexpr auto p =
      rexc::Literal{R"((?<left>\s*)\b(?:if|ifdef|else|elif)\b(?<right>[\s.]*))"};
  auto dynamic = rexc::compile(p.view());
  assert(dynamic);
  auto check = [](const auto& re) {
    View s = "λif if語 _if if0 if́\n　ifdef. \telse!!";
    auto at = s.find("ifdef");
    for (size_t i = 0; i <= at; ++i) {
      auto hit = re.search(s, i);
      auto left = std::max(s.find('\n'), rexc::utf8::impl::boundary(s, i));
      assert(hit && hit[0] == s.substr(left, at + 8 - left));
      assert(hit[1] == s.substr(left, at - left));
      assert(hit[2] == ". \t"sv);
    }
    auto hit = re.search(s, at + 1);
    assert(hit && hit[0] == " \telse"sv && hit[1] == " \t"sv && hit[2] == ""sv);
    assert(re.find_all(s).count() == 2);
    assert(!re.search(s, s.size()));
  };
  check(*dynamic);
  check(rexc::regex<p>);
}

void boundaries() {
  constexpr auto form = rexc::regex<R"((?i)\bCAFÉ\b)">;
  for (size_t n = 0; n < 80; n++) {
    auto s = std::string(n, ' ') + "cAfÉ";
    assert(form.search(s, n).view() == "cAfÉ" && !form.search(s, n + 1));
    assert(!form.search(s + "あ") && form.search(s + "☕"));
    assert(!form.search("Σ" + s.substr(n)));
    assert(form.search("\x80" + s.substr(n)).view() == "cAfÉ");
  }
  constexpr auto ending = rexc::regex<R"([0-9]{4}:\pL+)">;
  assert(!ending.find_all("log 12").count());
  assert(ending.find_all("4532:ya! 91").count() == 1);
  constexpr auto lines = rexc::regex<R"((?m)^\pL+:\s+\pN+\s+µs$)">;
  auto dynamic = rexc::compile(R"((?m)^\pL+:\s+\pN+\s+µs$)");
  assert(dynamic);
  std::string log =
      edges::repeat("abc: \n  २ µs\n☀: 50 µs\nabc: 4 µs \n", 40) + "最終: ８ µs";
  assert(lines.find_all(log).count() == 41);
  assert(dynamic->find_all(log).count() == 41);
  auto spaces = rexc::compile(R"((?m)^\s+:列$)");
  assert(spaces && !spaces->find_all(std::string(600, '\n')).count());
}

// Field widths are deliberately short on either side of a variable
// interior. Exercise every final byte of a SIMD block, including malformed
// scalars and an optional path which can also exit directly.
template <rexc::Literal P>
void field_boundaries() {
  constexpr auto fixed = rexc::regex<P>;
  auto dynamic = rexc::compile(P.view());
  assert(dynamic);
  Compiler compiler{P.view(), true};
  scalar::Alphabet alphabet;
  compiler.parse(&alphabet);
  auto& p = compiler.p;
  std::vector<size_t> scratch;
  auto compare = [&](View s) {
    Capture want[inline_slots]{};
    LargePlan::threads(p, s, Mode::full, 0, want, scratch,
                       scalar::Cursor{alphabet});
    auto check = [&](const auto& re) {
      auto m = re.match(s);
      assert(bool(m) == bool(want[0]));
      assert(re.contains(s) == bool(m) && re.test(s) == bool(m));
      assert(re.find_all(s).count() == size_t(bool(m)));
      assert(!re.search(s, 1));
      for (size_t i = 0; i < p.names.size(); ++i)
        assert(m[i] == want[i] && (!want[i] || m[i]->data() == want[i]->data()));
      ++comparisons;
    };
    check(fixed);
    check(*dynamic);
  };
  for (View s : {"a 3 b", "x  3 語", "x:42", "xQ:42", "x 9! 42 z", "x\n8 last",
                 "x \n ! ２３ 𠮷", "日::x_１２", "東京::::５", "a 3 b\n"})
    compare(s);
  std::string body = edges::repeat("a𠮷風Ω", 12);
  for (View lead : {"日 ", "x:", "a   "}) {
    for (View end : {" 24 ok", ":８８", "_２３"}) {
      auto input = std::string(lead) + body + std::string(end);
      compare(input);
      for (size_t i = lead.size(); i < lead.size() + body.size(); ++i) {
        char save = input[i];
        input[i] = char(255);
        compare(input);
        input[i] = i % 2 ? '\n' : '!';
        compare(input);
        input[i] = save;
      }
    }
  }
}

}  // namespace

int main() {
  boundaries();
  wide_transitions();
  keyword_padding();
  field_boundaries<R"(^(\S+)\s+(?:.*\s)?(?<status>\d+)\s+(\w+)$)">();
  field_boundaries<R"(^(x+)(?:.*:)?(\d+)$)">();
  field_boundaries<R"(^(\pL+):+([^!]*_)(\d+)$)">();
  field_boundaries<R"(^(\pL+).*:(\d+)$)">();
  periodic<R"(>((aB3_c)+)+\.)">(">", "aB3_c", ".");
  periodic<R"(>((aB3_c)+)+\.)", true>(">", "aB3_c", ".");
  periodic<R"(^始((東京)+)+終$)">("始", "東京", "終");
  periodic<R"((あ)(😀)*(🐇))">("あ", "😀", "🐇");
  periodic<R"((漢)(abc)+(ab))">("漢", "abc", "ab");
  periodic<R"(^((a)+)+(ab)$)">("", "a", "ab");
  periodic<R"(xy((a+)+)(!))", true>("xy", "a", "!");
  periodic<R"((a(bc)*)(x|b))", true>("a", "bc", "b");
  periodic<R"(((xy)+)((xy)+))">("", "xy", "xy");
  periodic<R"((a)*b?)">("", "a", "b");
  periodic<R"((x\0y)*\!)", true>("", "x\0y"sv, "!");
  periodic<R"(^row=((?<unit>abc_2)+)/$)", true>("row=", "abc_2", "/");
  periodic<R"((xy)((yz)+)(y))", true>("xy", "yz", "y");
  std::mt19937 random(1820);
  frozen<R"(^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$)">(random);
  frozen<R"(^(x+)(?:.*:)?(\d+)$)">(random);
  frozen<R"(^(x+)(?:.*:)?(\w+)$)">(random);
  frozen<R"(^(.*)(x+).*(x+)$)">(random);
  frozen<R"(^(\pL+):+([^!]*_)(\d+)$)">(random);
  frozen<R"(^(\pL+).*:(\d+)$)">(random);
  frozen<R"((?:\pL{1,12}\.\d{2} )+)">(random);
  frozen<R"(\pL+-\d\d;)">(random);
  frozen<R"(\pL\pM*)">(random);
  frozen<R"(\pL\pM*\d?)">(random);
  frozen<R"(\pL[\pL\pM]*)">(random);
  frozen<R"(:\pL+_\d+)">(random);
  frozen<R"(:\pL+_[\d:]+)">(random);
  frozen<R"(\p{L}+_\p{L}+)">(random);
  frozen<R"(\p{L}+…\p{L}+)">(random);
  frozen<R"(\p{L}{2,8}::\p{N}+)">(random);
  frozen<R"(\p{sc=Greek}+-\pL+)">(random);
  frozen<R"(\p{Han}+\p{Hiragana}{2,})">(random);
  frozen<R"(\p{L}{3,8}\s+\p{N}{2,4})">(random);
  frozen<R"([\p{sc=Hiragana}\p{sc=Katakana}]+-[0-9]{4})">(random);
  frozen<R"((\pL+)_([\pL\pN]+))">(random);
  frozen<R"(\pL+_\p{N}+!)">(random);
  frozen<R"(\b\pL+-\pL+\b)">(random);
  frozen<R"(\pL+Ω\pL+)">(random);
  frozen<R"(^\pL+:\s+\d+$)">(random);
  frozen<R"(\p{L}+:\s+\p{N}+(?:\.\p{N}+)?)">(random);
  frozen<R"((\pL{1,3})\s+(\pN{1,2}))">(random);
  frozen<R"((\pL+)(\pN+)(\pL+))">(random);
  frozen<R"(\b\pL+\b)">(random);
  frozen<R"(\b\w+\b)">(random);
  frozen<R"(\pL+[\-_]\pN+)">(random);
  frozen<R"((?i)\bMÜNCHEN\b)">(random);
  frozen<R"((?i)ΩΣ)">(random);
  frozen<R"(\pL{2,}::\pN+::\pL+)">(random);
  frozen<R"(\b\pL+市役所\b)">(random);
  frozen<R"((?:WARN|ERROR):\s+[^\s!]+)">(random);
  loop_priority<R"((foo|foobar)(.*)(baz|qux))">(random);
  loop_priority<R"((key|tag)=(.*?)(;|!))">(random);
  loop_priority<R"((key|tag)=(.*)(;|!))">(random);
  loop_priority<R"(^(.*)(a|b)$)">(random);
  loop_priority<R"((a.*?b)|(a))">(random);
  loop_priority<R"((a.*z)|(a))">(random);
  loop_priority<R"((.*?)b(.*)z)">(random);
  loop_priority<R"(^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$)">(random);
  frozen<R"((?:[\pL\pM]+ \d{3}, )+)">(random);
  frozen<R"((?:\pL\pM*)+)">(random);
  frozen<R"([^\n]+\?+)">(random);
  frozen<R"([^\t]+:[ \t]*)">(random);
  frozen<R"(\S+:\s+\p{Nd}+)">(random);
  frozen<R"(\p{N}+(?:\.\p{N}+)?\s*\p{L}+)">(random);
  frozen<R"((?:\pL|:|\pN)+)">(random);
  frozen<R"((?:\pL|\pN){2,6}(?:-\pN+)?)">(random);
  frozen<R"(\p{L}+|[, ])">(random);
  frozen<R"((?:\pL+?|x)+?::\d+)">(random);
  frozen<R"(\p{L}+|_+| )">(random);
  frozen<R"(\p{L}|x+)">(random);
  frozen<R"(\p{L}|\p{L}+)">(random);
  frozen<R"((?:\p{L}+?|\pN))">(random);
  frozen<R"((?m)^_\pL+_)">(random);
  frozen<R"((?m)^([:x])(\p{N}+))">(random);
  frozen<R"((?m)^\pL+_\pN+)">(random);
  frozen<R"((?m)^\pL\pN+)">(random);
  frozen<R"((?m)^\pL\pL?\pN+)">(random);
  frozen<R"((?m)^(\pL+)(_\d+))">(random);
  frozen<R"((?m)^\[\d+\])">(random);
  frozen<R"(\p{Sc}\s*\p{Nd}+(?:\.\p{Nd}{2})?)">(random);
  frozen<R"(漢[\pL]+!)">(random);
  frozen<R"((\pL{2})([\pL\pM]+)!)">(random);
  frozen<R"([\pL\pM]\pL+\d+)">(random);
  frozen<R"(「[^」\n]+」)">(random);
  frozen<R"((?:\p{sc=Han}+[では][。、])+)">(random);
  frozen<R"((?:[\x{800}-\x{a30}]+[\x{a10}-\x{1001}]|日文)+)">(random);
  frozen<R"((\s*)\b(?:x|xyz|abc|word)\b(\s*))">(random);
  frozen<R"(([…-]*)\b(?:abc|word|xyz|x)\b([: ]*))">(random);
  frozen<R"((\w*)\b(?:abc|xyz|x)\b(\s*))">(random);
  frozen<R"((\s*)\b(?:abc|xyz|x)(\s*))">(random);
  frozen<R"((\s*)\b(?:abc|xyz|x)\b(\s*)|語)">(random);
  frozen<R"(/info \pL+)">(random);
  frozen<R"((?m)^\pL+:\s+\d+\s+µs$)">(random);
  frozen<R"((?m)^\pL+_\pN+$)">(random);
  frozen<R"((?m)^\pL{1,3}_\pN+$)">(random);
  frozen<R"((?m)^\pL\s+\pN+$)">(random);
  frozen<R"((?m)^\pL+\s+$)">(random);
  frozen<R"((?m)^(\pL+)\s+(\d+)$)">(random);
  frozen<R"((?m)^\s+\pL+$)">(random);
  std::cout << comparisons << " frozen comparisons passed\n";
}

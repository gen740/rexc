#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdlib>
#include <rexc/diagnostics.hh>
#include <string>
#include <string_view>

#include "support/utf8_lowering.hh"
using namespace std::literals;
namespace u = rexc::utf8;
static_assert(u::regex<"[ぁ-ん]+">.match("あん"));
static_assert(!u::regex<"[ぁ-ん]+">.test("んゔ"));
static_assert(u::regex<".">.test("🦊"));
static_assert(u::regex<"">.find_all("猫🦊").count() == 3);
static_assert(u::regex<"狐+">.match("狐狐"));
static_assert(u::regex<"(?<a>.)">.search("猫").group<"a">() == "猫");

static_assert(u::regex<"(?s:.).">.test("\n狐"));
static_assert(!u::regex<"(?s:.).">.test("狐\n"));
static_assert(u::regex<"(?m)^.$">.search("xx\n猫\ny").view() == "猫");
static_assert(u::regex<R"([\d狐]+)">.test("2狐"));
static_assert(u::regex<R"([^\W]+)">.test("abc"));
static_assert(!u::regex<R"([^\W]+)">.test("狐"));

int main() {
  // Variable byte width with a fixed number of scalar values. A later
  // candidate can overlap a failed earlier attempt or a previous suffix.
  constexpr auto fixed = u::regex<"a(.{20})[x猫]">;
  std::string payload;
  for (int i = 0; i < 5; ++i) payload += "a¢猫🦊";
  auto long_text = "aa" + payload + "猫a" + payload + "x";
  auto dynamic = u::compile("a(.{20})[x猫]", rexc::no_jit);
  assert(dynamic);
  for (size_t i = 0; i <= long_text.size() + 1; ++i) {
    auto got = fixed.search(long_text, i);
    auto expected = dynamic->search(long_text, i);
    assert(got[0] == expected[0] && got[1] == expected[1]);
    if (got) {
      assert(got.view().data() == expected.view().data());
      assert(got[1]->data() == expected[1]->data());
    }
  }
  assert(fixed.search(long_text).view().data() == long_text.data() + 1);
  assert(fixed.search(long_text)[1] == payload);
  auto dot = u::compile(".");
  assert(dot);
  auto text = "A¢あ🦊\n猫"sv;
  for (auto c : {"A", "¢", "あ", "🦊", "猫"}) assert(dot->test(c));
  assert(!dot->test("\n") && !dot->test("猫犬"));
  auto check = [&](auto& re) {
    std::string_view expected[] = {"A", "¢", "あ", "🦊", "猫"};
    int n = 0;
    for (auto m : re.find_all(text)) {
      assert(n < 5 && m.view() == expected[n]);
      ++n;
    }
    assert(n == 5 && re.find_all(text).count() == 5);
    assert(re.search(text, 2).view() == "あ");
    assert(re.search(text, 4).view() == "🦊");
    assert(!re.search(text, 100));
    assert(re.match("\0"sv));
    assert(re.prefix("x\xff"sv).view() == "x");
    assert(re.search("x\xff"sv).view() == "x");
    assert(!re.test("x\xff"sv));
    assert(!re.search("\xffx"sv));
    for (auto bad : {"\x80"sv, "\xc0\x80"sv, "\xe0\x80\x80"sv, "\xed\xa0\x80"sv,
                     "\xf4\x90\x80\x80"sv, "\xf5\x80\x80\x80"sv, "\xf0\x90"sv}) {
      assert(!re.test(bad) && !re.prefix(bad) && !re.search(bad));
      assert(re.find_all(bad).count() == 0);
      for (auto m : re.find_all(bad)) {
        (void)m;
        assert(false);
      }
    }
  };
  check(*dot);
  check(u::regex<".">);
  // Force each cycle length, including incomplete terminal cycles.
  for (std::string_view unit : {"x", "é", "あ", "🦊"}) {
    auto loop = u::compile(".+!");
    auto raw = rexc::bytes::compile(u::impl::lower<".+!">().view());
    auto before = rexc::diagnostics::code_size(*raw);
    std::string text = "\n";
    for (int j = 0; j < 1024; ++j) text += unit;
    auto target = text + "!";
    assert(loop->search(target).view() == std::string_view(target).substr(1));
    assert(raw->search(target).view().data() == target.data() + 1);
    if (std::getenv("REXC_REQUIRE_JIT"))
      assert(rexc::diagnostics::code_size(*raw) > before);
    for (size_t i = 0; i < unit.size(); ++i) {
      auto tail = text + std::string(unit.substr(0, i));
      assert(!loop->search(tail));
      if (i) assert(!loop->search(tail + "!"));
    }
  }
  auto kana = u::compile("(?<kana>[ぁ-ん]+)");
  assert(kana && kana->search("漢あいう字")["kana"] == "あいう");
  assert(u::compile("[^あ]+")->search("あβ🦊").view() == "β🦊");
  assert(u::compile(R"(\D+)")->search("0β🦊").view() == "β🦊");
  assert(u::compile(R"(\xE9+)")->test("éé"));
  auto mixed = u::compile("[~-🦊]+");
  assert(mixed && mixed->search("A~¢猫🦊🦋").view() == "~¢猫🦊");
  // The lowering adapter reports original byte offsets, including EOF.
  auto unexpected = u::compile("猫)");
  auto truncated = u::compile("猫(");
  assert(!unexpected && unexpected.error().offset == 3);
  assert(!truncated && truncated.error().offset == 4);
  auto empty = u::compile("");
  assert(empty && empty->find_all(text).count() == 7);
  assert(empty->find_all({}).count() == 1);
  auto matches = empty->find_all(text);
  auto a = matches.begin();
  auto copy = a;
  ++a;
  assert(matches.count() == 7);
  assert((*copy).view().data() == text.data());
  assert((*a).view().data() == text.data() + 1);
  size_t offsets[] = {0, 1, 3, 6, 10, 11, 14};
  size_t i = 0;
  for (auto m : empty->find_all(text)) {
    assert(i < 7 && m.view().data() == text.data() + offsets[i]);
    ++i;
  }
  assert(i == 7);
  assert(!u::compile("\xff") && !u::compile("[ん-ぁ]") &&
         !u::compile(R"(\p{L})"));
}

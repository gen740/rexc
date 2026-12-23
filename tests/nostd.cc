// This translation unit must build with no C++ library headers or exceptions.
#include <rexc/rexc.hh>

namespace ns = rexc::bytes;

constexpr auto nullable = ns::regex<"(?<a>a)?(b*)">;
static_assert(sizeof(rexc::Capture) == sizeof(rexc::View));
static_assert(!rexc::Capture{nullptr, 0});
static_assert(rexc::Capture{rexc::View{}});
static_assert(!nullable.match(nullptr));
static_assert(!nullable.prefix(nullptr));
static_assert(!nullable.search(nullptr, 0));
static_assert(!nullable.test(nullptr));
static_assert(!nullable.contains(nullptr));
static_assert(!nullable.find_all(nullptr).count());
static_assert(!nullable.match(nullptr, 0));
static_assert(!nullable.prefix(nullptr, 1));
static_assert(!nullable.test(nullptr, 0));
static_assert(!nullable.contains(nullptr, 0));
static_assert(!nullable.search(nullptr, 0, 0));
static_assert(nullable.find_all(nullptr, 4).count() == 0);
static_assert(nullable.capture_count() == 2);
static_assert(nullable.match("", 0));
static_assert(!nullable.match("", 0)["a"]);
static_assert(nullable.match("", 0)["a"] == nullptr);
static_assert(nullptr != nullable.match("", 0)[2]);
static_assert(nullable.match("", 0)[1] != "" && nullable.match("", 0)[2] == "");
static_assert(nullable.match("", 0)[2]->empty());
static_assert(nullable.match("abb", 3).group<"a">() == "a");
static_assert(nullable.match("abb", 3).group<2>() == "bb");
static_assert(!nullable.match("abb", 3)["missing"]);
static_assert(!nullable.match("abb", 3)[3]);
static_assert(nullable.find_all("", 0).count() == 1);
static_assert(nullable.find_all("abb!", 4).count() == 3);
static_assert(nullable.search("a", 1, 1).view().empty());
static_assert(!nullable.search("a", 1, 2));
static_assert(ns::regex<"">.find_all("abc", 3).count() == 4);
static_assert(ns::regex<"a{256}">.test("a", 1) == false);
constexpr auto fixed = ns::regex<"(?<id>[a-z]{2})()$">;
static_assert(fixed.search("!ab", 3, 1)["id"] == "ab");
static_assert(fixed.search("!ab", 3, 0)[2] &&
              fixed.search("!ab", 3, 0)[2]->empty());
static_assert(!fixed.search("ab!", 3, 0) && !fixed.prefix("!ab", 3));
static_assert(fixed.contains("!ab", 3) && !fixed.test("!ab", 3));
static_assert(ns::regex<"^(a){3}$">.match("aaa", 3)[1] == "a");
static_assert(ns::regex<R"((?im)^([a-z]+)\b$)">.search("!\nFoo\n?", 7, 0)[1] ==
              "Foo");
static_assert(ns::regex<"(a*)(b*?)">.prefix("aaabb", 5).view() == "aaa");
static_assert(ns::regex<"(?i:[a-z]+)-[[:digit:]]{2,4}">.test("Id-010", 6));

int main() {
  // No terminator. Include a NUL byte, a high byte and an empty final match.
  char input[] = {'!', 'a', 0, char(0xff), 'a'};
  constexpr auto r = ns::regex<R"((a)(\x00[\x80-\xff])?)">;
  if (r.test(input, 5) || !r.contains(input, 5)) return 1;
  auto m = r.search(input, 5, 0);
  if (!m || m[1]->data() != input + 1 || m[2]->data() != input + 2 ||
      m[2]->size() != 2 || !r.test(input + 1, 3))
    return 2;
  auto next = r.search(input, 5, 2);
  if (!next || next[0]->data() != input + 4 || next[2]) return 3;
  size_t offset = 0;
  for (auto hit : ns::regex<"">.find_all(input, 5)) {
    if (!hit[0] || hit[0]->data() != input + offset++) return 4;
  }
  if (offset != 6) return 5;
  char run[256];
  for (auto& c : run) c = 'a';
  if (!ns::regex<"a{256}">.test(run, sizeof(run))) return 6;
  constexpr auto kana = rexc::regex<R"((?<word>\p{Hiragana}+)-\d{2})">;
  if (kana.match("かな-42")["word"] != "かな") return 7;
  auto dyn = rexc::compile(R"((?<word>\p{Hiragana}+)-\d{2})");
  if (!dyn || dyn->search("!かな-42")["word"] != "かな") return 8;
  auto bytes = ns::compile("(a+)", 4);
  if (!bytes || bytes->find_all(input, 5).count() != 2 ||
      bytes->search(input, 5, 0)[1] != "a")
    return 9;
  auto missing = rexc::compile("()?", rexc::no_jit);
  if (!missing || missing->match(nullptr, 0) || !missing->match("", 0)[1] ||
      missing->find_all(nullptr, 0).count())
    return 10;
  if (rexc::compile(nullptr, 0) || ns::compile(nullptr, 0)) return 11;
  const char* invalid[] = {"(",     "[",      "a{9,2}",     "\\1",
                           "[z-a]", "(?<>x)", "(a){999999}"};
  for (auto bad : invalid) {
    auto x = ns::compile(bad);
    auto y = rexc::compile(bad);
    if (x || y || x.error().detail.empty() || y.error().detail.empty())
      return 12;
  }
  if (rexc::compile(R"(\p{absent})") || rexc::compile(R"(\x{d800})")) return 13;
  const char* null = nullptr;
  if (rexc::compile(null) || ns::compile(nullptr, rexc::no_jit) ||
      missing->match(null) || missing->prefix(null) || missing->search(null) ||
      missing->test(null) || missing->contains(null) ||
      missing->find_all(null).count())
    return 14;
  auto native = ns::compile("^([a-z]+):([0-9]+)$");
  if (!native || !native->test("port:8080") ||
      native->match("port:8080")[2] != "8080")
    return 15;
#if defined(REXC_TEST_NATIVE)
  if (native->jit_status() != rexc::JitStatus::ready) return 16;
#endif
  auto wide = ns::compile("(a)(b)(c)(d)(e)(f)(g)(h)(i+)");
  ns::Captures caps;
  if (!wide || wide->search("abcdefghii", caps)[9] != "ii" ||
      wide->search(null, caps))
    return 17;
  char haystack[4099];
  for (auto& c : haystack) c = '.';
  auto choices = ns::compile("ERROR|FATAL|PANIC|WARN|INFO");
  for (size_t i = 0; i < 5; ++i) haystack[4094 + i] = "ERROR"[i];
  if(!choices || choices->search(haystack,sizeof(haystack),0).view().data()!=haystack+4094 ||
     choices->find_all(haystack,sizeof(haystack)).count()!=1 ||
     ns::regex<"ERROR|FATAL|PANIC|WARN|INFO">.find_all(haystack,sizeof(haystack)).count()!=1)
    return 18;

  auto nested = ns::compile(R"((a|ab)+?(b+)!)");
  if (!nested || nested->match("ababbb!")[1] != "a" ||
      nested->match("ababbb!")[2] != "bbb")
    return 19;
  auto expanded = ns::compile("[a-z]{300,320}!");
  for (size_t i = 0; i < 310; ++i) haystack[i] = 'z';
  haystack[310] = '!';
  if (!expanded || !expanded->test(haystack, 311) ||
      !expanded->contains(haystack, 320))
    return 20;
  auto words = rexc::compile(R"(\b(\p{L}+)\b)");
  if (!words || words->find_all("cat 猫 πόλη").count() != 3) return 21;
  auto scalar = rexc::compile("[ぁ-ん]+");
  if (!scalar || scalar->prefix("かな!").view() != "かな") return 22;
  auto pairs = rexc::compile(R"([\x{101}\x{201}\x{10ffff}]x|\p{Any})");
  if (!pairs) return 23;
  for (int i = 0; i < 3; ++i)
    if (pairs->find_all("\u0101x!\u0201x\U0010ffffx").count() != 4) return 24;
  return 0;
}

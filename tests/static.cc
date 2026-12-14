#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <rexc/static.hh>

using rexc::detail::SpanPlan;
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"([ab]*?)+!"}>)
                  .kind == SpanPlan::common);
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"(a+)|(b+)"}>).kind ==
              SpanPlan::per_state);
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"(a|)*b"}>).kind ==
              SpanPlan::before_last);
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"(.*)!(.*)"}>).kind ==
              SpanPlan::fallback);
static_assert(rexc::regex<"([ab]*?)+!">.match("abba!")[1] == "abba");
static_assert(!rexc::regex<"(a+)|(b+)">.match("bb")[1]);
static_assert(rexc::regex<"(a|)*b">.match("b")[1] == "");
static_assert(rexc::regex<"(a|)*b">.match("aab")[1] == "a");

// '!' and 'a' use bit 33 of different 64-bit class words.
static_assert(!rexc::regex<"(a*?)(b+?)!">.match("ba"));
static_assert(rexc::regex<"(a*?)(b+?)!">.match("b!")[2] == "b");
static_assert(!rexc::regex<"(a*)(b+)!">.match("ba"));
static_assert(rexc::regex<"(a*)(b+)!">.match("aabb!")[1] == "aa");

constexpr auto date = rexc::regex<R"((?<year>\d{4})-\d{2}-\d{2})">;
static_assert(rexc::match(date, "2026-12-14").group<"year">() == "2026");
static_assert(rexc::test(rexc::regex<"">, ""));
static_assert(rexc::search(rexc::regex<"a|bc">, "xbc").view() == "bc");
static_assert(rexc::prefix(rexc::regex<"a+">, "aa!").view() == "aa");
// Exercise the full capture bank and the last slot in the instruction array.
static_assert(rexc::regex<"()()()()()()()()()()()()()()()()"
                          "()()()()()()()()()()()()()()()()">.match("")[32]);
static_assert(!rexc::regex<"a{255}">.test(""));
constexpr auto generated = [] {
  char text[161]{};
  std::fill_n(text, 160, 'a');
  return rexc::Literal{text};
}();
static_assert(rexc::regex<generated>.test(generated.view()));

static_assert([] {
  int count = 0;
  for (auto m : rexc::find_all(rexc::regex<"[0-9]+">, "a12b34"))
    count += m.view().size();
  return count == 4;
}());

// Compare every transition, including unreachable input classes and the
// rejecting state, with the runtime compiler's class-by-class construction.
template <rexc::Literal P>
void check_table() {
  constexpr auto& fixed = rexc::detail::program<P>;
  auto runtime = rexc::detail::Compiler{P.view()}.build();
  assert(fixed.classes == runtime.classes);
  assert(fixed.width == runtime.width);
  assert(fixed.rows.size() == runtime.rows.size());
  for (std::size_t i = 0; i < fixed.rows.size(); ++i)
    assert(fixed.rows[i].accept == runtime.rows[i].accept);
  assert(std::equal(fixed.edges.begin(), fixed.edges.end(),
                    runtime.edges.begin(), runtime.edges.end()));
}

int main() {
  check_table<"">();
  check_table<R"((ab|a[bc]|[a-z])+d?)">();
  check_table<R"(^([\x00-\x7f]|[\x80-\xff]){2}$)">();
  check_table<R"(\b(cat|dog)\b)">();
}

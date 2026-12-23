#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <rexc/detail/api/bytes_static.hh>
#include <string>
#include <string_view>
#include <vector>

using rexc::detail::SpanPlan;
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"([ab]*?)+!"}>)
                  .kind == SpanPlan::common);
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"(a+)|(b+)"}>).kind ==
              SpanPlan::per_state);
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"(a|)*b"}>).kind ==
              SpanPlan::before_last);
static_assert(SpanPlan(rexc::detail::program<rexc::Literal{"(.*)!(.*)"}>).kind ==
              SpanPlan::fallback);
static_assert(rexc::bytes::regex<"([ab]*?)+!">.match("abba!")[1] == "abba");
static_assert(!rexc::bytes::regex<"(a+)|(b+)">.match("bb")[1]);
static_assert(rexc::bytes::regex<"(a|)*b">.match("b")[1] == "");
static_assert(rexc::bytes::regex<"(a|)*b">.match("aab")[1] == "a");

// '!' and 'a' use bit 33 of different 64-bit class words.
static_assert(!rexc::bytes::regex<"(a*?)(b+?)!">.match("ba"));
static_assert(rexc::bytes::regex<"(a*?)(b+?)!">.match("b!")[2] == "b");
static_assert(!rexc::bytes::regex<"(a*)(b+)!">.match("ba"));
static_assert(rexc::bytes::regex<"(a*)(b+)!">.match("aabb!")[1] == "aa");

constexpr auto date = rexc::bytes::regex<R"((?<year>\d{4})-\d{2}-\d{2})">;
static_assert(date.match("2026-12-14").group<"year">() == "2026");
static_assert(rexc::bytes::regex<"">.test(""));
static_assert(rexc::bytes::regex<"a|bc">.search("xbc").view() == "bc");
static_assert(rexc::bytes::regex<"a+">.prefix("aa!").view() == "aa");
// Exercise both compact and expanded capture storage.
constexpr auto many = rexc::bytes::regex<
    "()()()()()()()()()()()()()()()()"
    "()()()()()()()()()()()()()()()()(?<tail>a+)">;
static_assert(many.search("!aaa")[33] == "aaa");
static_assert(many.match("aa").group<"tail">() == "aa");
static_assert(!many.test("!"));
constexpr auto maximum = [] {
  char pattern[515]{};
  for (int i = 0; i < 256; ++i) {
    pattern[2 * i] = '(';
    pattern[2 * i + 1] = ')';
  }
  pattern[512] = 'a';
  pattern[513] = '+';
  return rexc::Literal{pattern};
}();
static_assert(rexc::bytes::regex<maximum>.capture_count() == 256);
constexpr auto branches = rexc::bytes::regex<
    "()()()()()()()()()()()()()()()()"
    "()()()()()()()()()()()()()()()()(a{130}|b{130})">;
static_assert(branches.capture_count() == 33);

static_assert(rexc::bytes::regex<"()()()()()()()()()()()()()()()()"
                          "()()()()()()()()()()()()()()()()">.match("")[32]);
static_assert(!rexc::bytes::regex<"a{255}">.test(""));
static_assert(!rexc::bytes::regex<"a{256}">.test("x"));
static_assert(rexc::bytes::regex<"(?m)^(foo)$">.search("x\nfoo\ny")[1] == "foo");
static_assert(!rexc::bytes::regex<"(?m)^foo$">.test("x\nfoo"));
constexpr auto generated = [] {
  char text[161]{};
  std::fill_n(text, 160, 'a');
  return rexc::Literal{text};
}();
static_assert(rexc::bytes::regex<generated>.test(generated.view()));

static_assert([] {
  int count = 0;
  for (auto m : rexc::bytes::regex<"[0-9]+">.find_all("a12b34"))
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

// Full-span capture recipes must preserve empty and nested groups.
constexpr auto envelope = rexc::bytes::regex<R"((?s)^(..)(.*)()(.)$)">;
static_assert(envelope.search("ab\ncd")[2] == "\nc");
static_assert(envelope.prefix("abc")[3] == "");
static_assert(!envelope.test("ab") && !envelope.search("abc", 1));
static_assert(!rexc::bytes::regex<"^((aaa)|(aa))$">.search("aaaa"));
static_assert(rexc::bytes::regex<"^a{2,5}$">.test("aaa"));
constexpr auto fields = rexc::bytes::regex<R"(^([a-z]+)(?:\t(.+))?$)">;
static_assert(fields.search("ab\tx")[2] == "x");
static_assert(!fields.search("ab")[2] && !fields.search("ab\t"));
static_assert(!fields.search("ab", 1));
static_assert(!rexc::bytes::regex<"^(a+)(a+)">.match("a"));
static_assert(rexc::bytes::regex<"^(a+)(a+)">.match("aaa")[1] == "aa");
static_assert(!rexc::bytes::regex<"^(a+)">.match("aaa!"));
static_assert(rexc::bytes::regex<"^(a+)">.prefix("aaa!")[1] == "aaa");
static_assert(rexc::detail::program<rexc::Literal{"abcdefgh"}>.rows.empty());

// Compare the optimized static entry points to ordered NFA execution,
// checking positions as well as contents (especially empty captures).
template <rexc::Literal P>
void check_spans() {
  using namespace rexc::detail;
  constexpr auto re = rexc::bytes::regex<P>;
  auto p = Compiler{P.view()}.build();
  std::vector<size_t> banks(bank_words(p.code.size(), p.names.size()));
  constexpr char alphabet[] = {'a', 'b', '\t', '\n', '!'};
  for (unsigned bits = 0; bits < 3906; ++bits) {
    char buf[5]{};
    size_t n = 0;
    for (auto v = bits; v; v = (v - 1) / 5) buf[n++] = alphabet[(v - 1) % 5];
    View s(buf, n);
    auto check = [&](Mode mode, size_t start, auto m) {
      Capture out[Names::compact]{};
      execute(p, s, mode, start, banks.data(), out);
      for (size_t i = 0; i < p.names.size(); ++i) {
        assert(m[i] == out[i]);
        if (out[i]) assert(m[i]->data() == out[i]->data());
      }
      if (mode == Mode::full) assert(re.test(s) == bool(out[0]));
    };
    check(Mode::full, 0, re.match(s));
    check(Mode::prefix, 0, re.prefix(s));
    check(Mode::search, 0, re.search(s));
    check(Mode::search, 1, re.search(s, 1));
  }
}

static_assert(
    rexc::bytes::regex<"^[ab]{33}$">.match("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
static_assert(!rexc::bytes::regex<"^[ab]{33}$">.search(
    "baaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
static_assert(rexc::bytes::regex<R"(\b(alpha|beta|gamma|delta)\b)">.search(
                  "!beta")[1] == "beta");

int main() {
  constexpr auto bounded = rexc::bytes::regex<R"(^((aaa)|(aa))$)">;
  const auto short_range = bounded.find_all("a");
  const auto long_range = bounded.find_all("aaaaaa");
  assert(short_range.begin() == short_range.end());
  assert(long_range.begin() == long_range.end());
  assert((*bounded.find_all("aa").begin())[3] == "aa");
  check_spans<R"(.*[^a]|a)">();
  check_spans<R"([ab]*a|[^a])">();
  {
    constexpr auto greedy = rexc::bytes::regex<R"([ab]*a|[^a])">;
    constexpr std::string_view text = "babb!bbaab!aaa";
    size_t pos = 0;
    for (auto m : greedy.find_all(text)) {
      auto next = greedy.search(text, pos);
      assert(m.view() == next.view() && m.view().data() == text.data() + pos);
      pos += m.view().size();
    }
    assert(pos == text.size());
  }
  check_spans<R"(.abb|b)">();
  check_spans<R"((a(b)??|b)b)">();
  check_spans<R"(^.a(a|b))">();
  check_spans<R"(^((a|aa)+)(b*?)$)">();
  check_spans<R"(^((a|)+)(b*)$)">();
  check_spans<R"(^([^!]+)!(.*?)(b*)$)">();
  constexpr auto all_lines = rexc::bytes::regex<R"((?m)^.*$)">;
  constexpr auto nonempty = rexc::bytes::regex<R"((?m)^.+$)">;
  static_assert(all_lines.search("xy\n\nz", 1).view().empty());
  static_assert(all_lines.search("xy\n", 3));
  static_assert(!all_lines.search("xy\n", 4));
  static_assert(nonempty.search("xy\n\nz\r\n", 1).view() == "z\r");
  static_assert(!nonempty.search("\n\n"));
  auto record = std::string(200, 'a') + "!b";
  auto fields_hit = rexc::bytes::regex<R"(^([^!]+)!(.*?)(b*)$)">.search(record);
  assert(fields_hit[1]->size() == 200 && fields_hit[2] == "" &&
         fields_hit[3] == "b");

  check_spans<R"(\b\w+a\b)">();
  check_spans<R"(\b\w+\s+a\s+\w+\b)">();
  check_spans<R"((a+)!(b+))">();
  check_spans<R"(\b(a|bb|ab|baa|abab|aabb)\b)">();
  {
    constexpr auto fixed = rexc::bytes::regex<"[ab]{65}">;
    std::array<char, 131> data;
    data.fill('a');
    std::string_view s(data.data(), data.size());
    for (size_t i = 0; i < 65; ++i) {
      data[i] = '!';
      assert(fixed.search(s).view().data() == s.data() + i + 1);
      assert(!fixed.prefix(s));
      assert(!fixed.match(s.substr(0, 65)));
      data[i] = 'a';
    }
    assert(!fixed.search(s, 132));
  }
  assert(rexc::bytes::regex<maximum>.match("aa")[256] == "");
  // Exercise the frozen instruction path beyond the compact DFA bitset.
  char run[258];
  std::fill_n(run, 258, 'a');
  run[0] = '!';
  run[257] = 'b';
  constexpr auto wide = rexc::bytes::regex<"(a{256})(b?)">;
  std::string_view text(run, 258);
  assert(wide.test(text.substr(1)) && !wide.test(text));
  assert(wide.prefix(text.substr(1))[1] == text.substr(1, 256));
  assert(wide.search(text)[2] == "b" && !wide.search(text, 2));
  assert(!wide.search(text, text.size() + 1));
  size_t lines = 0;
  for (auto m : rexc::bytes::regex<"(?m)^([ab]+)$">.find_all("a\nx\nab\nb")) {
    assert(m[1] == m.view());
    ++lines;
  }
  assert(lines == 3);
  char repeated[131];
  std::fill_n(repeated, 131, 'b');
  assert(branches.search({repeated, 131})[33] ==
         std::string_view(repeated, 130));
  assert(!branches.test({repeated, 131}));
  // Fixed lead count, variable byte width and overlapping candidate starts.
  constexpr auto tail =
      rexc::bytes::regex<R"((?m)a(?:a|\xc2[\x80-\xbf])([xy])$)">;
  static_assert(tail.search("aaaax")[1] == "x");
  static_assert(tail.search("a¢y")[1] == "y");
  static_assert(!tail.search("a¢y", 1));
  static_assert(!tail.search("a\x80\x80x"));
  static_assert(tail.search("a\x80\x80xaaay").view() == "aay");
  check_spans<R"([ab]{0,2}(ab|a|b))">();
  check_spans<R"([ab]{1,3}(b|ab))">();
  check_spans<R"([ab]*ab$)">();
  check_spans<R"(^.ab[ab]*$)">();
  check_spans<R"((a{3})|)">();
  check_spans<R"(([ab]ab|[ab]ba))">();
  check_spans<R"((aaa)|(aa)|(a)|(bb)|(b)|(a)|(b)|(a)|(b))">();
  check_spans<R"((a+)|(b+)|(a)|(b)|(a)|(b)|(a)|(b)|(a))">();
  check_spans<R"((a)|(aa)|(ab)|(b)|(bb)|(a)|(a)|(b)|(b))">();
  check_spans<R"((?s)^(..)(.*)()(.)$)">();
  check_spans<R"(^([a-z]+)(?:\t(.+))?$)">();
  check_spans<R"(^([a-z]+)(\t+)\b)">();
  check_spans<R"(^((aaa)|(aa))$)">();
  check_spans<R"(^(a*)(b+))">();
  check_spans<R"(^(a+)(a+))">();
  check_spans<R"(^([a-z]{2})(.)$)">();
  size_t hits = 0;
  for (auto m : fields.find_all("ab\tx")) {
    assert(m[1] == "ab" && m[2] == "x");
    ++hits;
  }
  assert(hits == 1);
  check_table<"">();
  check_table<R"((ab|a[bc]|[a-z])+d?)">();
  check_table<R"(^([\x00-\x7f]|[\x80-\xff]){2}$)">();
  check_table<R"(\b(cat|dog)\b)">();
}

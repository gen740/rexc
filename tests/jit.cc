#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <cstdlib>
#include <rexc/bytes.hh>
#include <rexc/diagnostics.hh>
#include <string>
#include <thread>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

using namespace std::literals;

void compare(std::string_view pattern, std::string_view value) {
  auto general = rexc::detail::Compiler{pattern}.build();
  auto result = rexc::bytes::compile(pattern);
  assert(result);
  assert((result->jit_status() == rexc::JitStatus::ready) ==
         (rexc::diagnostics::code_size(*result) != 0));
  assert(rexc::diagnostics::code_size(*result) <= 16384);
  assert(result->test(value) == rexc::detail::test(general, value));
  for (auto mode : {rexc::detail::Mode::full, rexc::detail::Mode::search,
                    rexc::detail::Mode::prefix}) {
    std::array<rexc::detail::Capture, 33> expected{};
    std::vector<size_t> scratch(4 * general.code.size() * general.names.size());
    rexc::detail::execute(general, value, mode, 0, scratch.data(),
                          expected.data());
    if (mode == rexc::detail::Mode::full)
      assert(result->test(value) == bool(expected[0]));
    auto got = mode == rexc::detail::Mode::full     ? result->match(value)
               : mode == rexc::detail::Mode::prefix ? result->prefix(value)
                                                    : result->search(value);
    for (size_t i = 0; i < general.names.size(); ++i) {
      assert(expected[i] == got[i]);
      if (expected[i]) assert(expected[i]->data() == got[i]->data());
    }
  }
}

void bounds() {
#if defined(__APPLE__) || defined(__linux__)
  auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  auto* data = static_cast<char*>(mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANON, -1, 0));
  assert(data != MAP_FAILED);
  assert(mprotect(data + page, page, PROT_NONE) == 0);
  for (size_t n = 1; n <= 65; ++n) {
    auto* start = data + page - n;
    for (size_t i = 0; i < n; ++i)
      start[i] = static_cast<char>(i % 3 ? 128 + i : 0);
    std::string_view s(start, n);
    auto r = rexc::bytes::compile(s);
    assert(r && r->test(s));
    assert(!r->test(s.substr(1)));
    for (size_t i = 0; i < n; ++i) {
      start[i] ^= 1;
      assert(!r->test(s));
      start[i] ^= 1;
    }
  }
  assert(munmap(data, page * 2) == 0);
#endif
}

void dynamic_paths() {
  using namespace rexc::detail;
  auto pat = R"(([^ ]+) ([0-9]+):([abc]?)[!]{2})";
  auto re = rexc::bytes::compile(pat);
  if (std::getenv("REXC_REQUIRE_JIT")) {
    Compiled compiled(pat, true);
    assert(compiled.tagged);
    assert(Compiled("abcdefghijklmnopqrst([ab]+)!", true).tagged);
    assert(Compiled("([ac]+)d", false).tagged == nullptr);
    assert(Compiled("([ac])z", true).verify_fixed);
  }
  assert(re->match("x 123:b!!")[2] == "123");
  assert(re->prefix("x 123:!! trailing")[3] == "");
  assert(re->search(" bad x 1:a!!")[1] == "x");
  assert(std::ranges::distance(re->find_all("x 1:a!! y 2:b!!")) == 2);
  for (auto input : {"", "x", "x 2:", "x 2:!", "x 2:c!", "x 2:a!!", "x 2:!! "})
    compare(pat, input);
  compare("(a+)b", std::string(4096, 'a'));
  compare("(a+)b", std::string(4096, 'a') + "!aab");
  // The first full test may race a status query, a size sample and a
  // search on another copy. Searches alone need no full-match code.
  auto pending = rexc::bytes::compile(R"(["'][^"']{0,30}[?!.]["'])");
  assert(pending && pending->search(R"(a "hi!" b)"));
  assert(rexc::diagnostics::code_size(*pending) == 0);
  std::array<std::thread, 6> users;
  for (size_t i = 0; i < users.size(); ++i)
    users[i] = std::thread([re = *pending, i] {
      for (int j = 0; j < 64; ++j) {
        if (i == 0)
          (void)re.jit_status();
        else if (i == 1)
          (void)rexc::diagnostics::code_size(re);
        else if (i == 2)
          assert(re.search(R"(a "hi!" b)").view() == R"("hi!")");
        else
          assert(re.test(R"("hi!")") && !re.test(R"("hi")"));
      }
    });
  for (auto& t : users) t.join();
  if (std::getenv("REXC_REQUIRE_JIT"))
    assert(rexc::diagnostics::code_size(*pending) > 0);

  auto shared = rexc::bytes::compile("(?:[a-z]+!|[0-9]+#)");
  auto initial = rexc::diagnostics::code_size(*shared);
  std::string run = ".." + std::string(8192, 'x') + "!";
  std::array<std::thread, 4> threads;
  for (auto& t : threads)
    t = std::thread([&] {
      for (int j = 0; j < 20; ++j)
        assert(shared->search(run).view().data() == run.data() + 2);
    });
  for (auto& t : threads) t.join();
  if (std::getenv("REXC_REQUIRE_JIT"))
    assert(rexc::diagnostics::code_size(*shared) > initial);
  auto warm = rexc::diagnostics::code_size(*shared);
  assert(shared->search(run) && rexc::diagnostics::code_size(*shared) == warm);
  auto portable = rexc::bytes::compile("(?:[a-z]+!|[0-9]+#)", rexc::no_jit);
  assert(portable->search(run) && rexc::diagnostics::code_size(*portable) == 0);
  compare("(?:[a-z]+!|[0-9]+#)", run);
  // Exceed the lazy state budget after a long dead prefix.
  std::string input(2048, '!');
  for (int j = 0; j < 128; ++j)
    for (int k = 0; k < 7; ++k) input += (j >> k) & 1 ? 'x' : 'y';
  input += "xxxxxxxz";
  auto pattern = "[xy]*x[xy]{6}z";
  auto p = Compiler{pattern}.build();
  LazySearch::Resume resume;
  Capture hit;
  assert(LazySearch::search(p, input, 0, &hit, static_cast<HotLoops*>(nullptr),
                            &resume));
  assert(resume.pos == View::npos);
  assert(hit && hit->data() == input.data() + 2048 &&
         hit->size() == input.size() - 2048);
  compare(pattern, input);
}

}  // namespace

int main() {
  dynamic_paths();
  using rexc::JitStatus;
  assert(rexc::bytes::compile("abc", rexc::no_jit)->jit_status() ==
         JitStatus::disabled);
  rexc::detail::Native image;
  auto long_program = rexc::detail::Compiler{"[a-z]{12}z"}.build();
  auto short_program = rexc::detail::Compiler{"a"}.build();
  image.build(long_program, {});
  image.build(short_program, {});
  if (image.get()) {
    assert(image.status() == JitStatus::ready && image.get()("a", 1));
#ifdef REXC_DETAIL_NATIVE
    const auto allocated = rexc::detail::pages::slab.rounded(image.size());
    rexc::detail::Native neighbor;
    neighbor.build(short_program, {});
    assert(neighbor.get() && neighbor.get() != image.get());
    assert(allocated <= 16384);
#if defined(__x86_64__)
    auto code = reinterpret_cast<const unsigned char*>(image.get());
    for (size_t i = image.size(); i < allocated; ++i) assert(code[i] == 0xcc);
#elif defined(__aarch64__)
    auto code = reinterpret_cast<const std::uint32_t*>(image.get());
    for (size_t i = image.size() / 4; i < allocated / 4; ++i)
      assert(code[i] == 0xd4200000u);
#endif
#endif
  }
  image.reset();
  assert(!image.get() && !image.size() && image.status() == JitStatus::disabled);
  for (auto pat : {R"(\b[a-z]+\b)", R"(.\b.)", R"(\b|a)", R"(a\bb)", R"(a\b!)",
                   "a*?b", "a{0,2}?a", "a(?i)b", "(?i:a)b", "(a+?)(a*)"})
    for (auto text :
         {"", "a", "ab", "aB", "AB", "Ab", "aa", "aaa", "a!", "!b", "!"})
      compare(pat, text);
  bounds();
  // Exercise ambiguous exits, repeated classes, absent tags and searches
  // that must resume immediately after a rejected delimiter.
  for (auto pat :
       {"(a){0}b+",  "(a+)(b+)", "a+b+c",         "a+b+ab",       "a+b+a+z",
        "a+b?abc",   "a+b?c",    "ab?cde",        "aab?abc",      "a?b+",
        "a+a",       "a+ab",     "a+(b|c)",       "a+b+[abc]+",   "a+b+(c)?",
        "(a+) (b+)", "^a+b",     "[ab]+@b+[.]c+", "ab?://[a-z]+", "a+bc.*z",
        "a.*z",      "a[ab]+c",  "a+(bc)*d"}) {
    for (auto text : {"",
                      "a",
                      "ab",
                      "b",
                      "aa",
                      "aabb",
                      "aabbbbbc",
                      "aa bc",
                      "aabbab",
                      "bacaabbabc",
                      "abcdeacde",
                      "aacdeaabc",
                      "ab:/a a://b",
                      "aaa@bb a@bbb.cc",
                      "a@b.cc",
                      "aab@b.cc",
                      "a://a ab://b",
                      "aaabczzz",
                      "abcz",
                      "aaabababc"})
      compare(pat, text);
  }
  compare("a[ab]+c", std::string(1024, 'a'));
  static_assert(rexc::bytes::regex<"([ab]+) (c+)">.match("ab ccc").group<2>() ==
                "ccc");
  static_assert(!rexc::bytes::regex<"(a){0}b+">.match("bb")[1]);
  auto links =
      rexc::bytes::regex<"ab?://[a-z]+">.find_all("ab:/x a://aab://b ab://c");
  auto it = links.begin();
  assert((*it).view() == "a://aab");
  ++it;
  assert((*it).view() == "ab://c");
  ++it;
  assert(it == std::default_sentinel);
  auto portable = rexc::bytes::compile("[0-9]{2}", rexc::no_jit);
  assert(portable && (portable->jit_status() != rexc::JitStatus::ready) &&
         portable->test("23") && !portable->test("a2"));
  // This DFA has many byte boundaries per state and exceeds the code
  // buffer. The portable table must remain usable.
  auto oversized = rexc::bytes::compile("[acegikmoqsuwy]{120}");
  assert(oversized && (oversized->jit_status() != rexc::JitStatus::ready) &&
         rexc::diagnostics::code_size(*oversized) == 0);
  assert(oversized->test(std::string(120, 'c')));
  assert(!oversized->test(std::string(120, 'b')));
  auto direct = rexc::bytes::compile("status-ready");
  if (std::getenv("REXC_REQUIRE_JIT")) {
    auto dfa = rexc::bytes::compile("(ab|a)+[0-9]*");
    assert(direct && (direct->jit_status() == rexc::JitStatus::ready) &&
           direct->test("status-ready"));
    assert(dfa && (dfa->jit_status() == rexc::JitStatus::ready) &&
           dfa->test("aba123"));
  }
  if ((direct->jit_status() == rexc::JitStatus::ready)) {
    assert(rexc::diagnostics::code_size(*direct) < 100);
  }
#ifdef REXC_DISABLE_JIT
  assert((direct->jit_status() != rexc::JitStatus::ready) &&
         rexc::diagnostics::code_size(*direct) == 0);
#endif
  for (auto pat : {"[a-b]+", "[a-c]*", "b+", "a{0}b+", "(a{0})b+", "[a-b]+$",
                   "[0-9]*", "a+b"}) {
    for (auto input :
         {"", "a", "b", "bb", "bba", "abc", "xaa", "123", "aaaz", "ab"})
      compare(pat, input);
  }
  for (auto pat :
       {"", "^", "$", "^$", "^abc", "abc$", "^abc$", "(a())(bc)", "(a{0})(b)",
        "[a-c]bc", "(?:ab)c", "a{0}", "[a-z]{3}", "a\\.b", "(abc){2}",
        "(abc|ab)", "a*", "(a)(b)(c)(d)(e)(f)(g)(h)(i)"}) {
    for (auto input :
         {"", "abc", "abcabc", "a.bc", "b", "xabc", "abcx", "abcdefghi"})
      compare(pat, input);
  }
  compare("a\0b"sv, "xa\0b"sv);
  auto named = rexc::bytes::compile(std::string("(?<alpha>ab)(?<beta>cd)"))
                   ->search("xabcdy");
  assert(named["alpha"] == "ab" && named["beta"] == "cd");
  auto fallback =
      rexc::bytes::compile(
          std::string(
              "(?<a>a+)(b)(?<longer_capture_name_than_inline_storage>c+)"))
          ->match("aabcc");
  assert(fallback["a"] == "aa" &&
         fallback["longer_capture_name_than_inline_storage"] == "cc");
  // Interleave page publication and reuse while a previously returned
  // regex is executing on other threads.
  auto keep = rexc::bytes::compile("keep-alive");
  auto shared = rexc::bytes::compile("([ab]{1,80}://[a-z]+)");
  assert(shared);
  std::array<std::thread, 4> threads;
  for (auto& t : threads)
    t = std::thread([&] {
      for (int i = 0; i < 200; ++i) {
        int count = 0;
        for (const auto& result : shared->find_all("a://b bb://ac")) {
          auto v = result.view();
          assert(v == (count++ ? "bb://ac" : "a://b"));
          assert(shared->search(" b://a")[1] == "b://a");
        }
        assert(count == 2);
        auto s = std::to_string(i) + "-status";
        auto r = rexc::bytes::compile(s);
        assert(r && r->test(s) && !r->test("keep-alive"));
        assert(keep->test("keep-alive") && !keep->test(s));
      }
    });
  for (auto& t : threads) t.join();
}

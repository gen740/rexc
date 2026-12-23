#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <rexc/bytes.hh>
#include <rexc/diagnostics.hh>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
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
    std::array<rexc::detail::Capture, rexc::detail::Names::compact> expected{};
    std::vector<size_t> scratch(
        rexc::detail::bank_words(general.code.size(), general.names.size()));
    rexc::detail::execute(general, value, mode, 0, scratch.data(),
                          expected.data());
    if (mode == rexc::detail::Mode::full)
      assert(result->test(value) == bool(expected[0]));
    auto got = mode == rexc::detail::Mode::full     ? result->match(value)
               : mode == rexc::detail::Mode::prefix ? result->prefix(value)
                                                    : result->search(value);
    if (mode == rexc::detail::Mode::search)
      assert(result->contains(value) == bool(expected[0]));
    for (size_t i = 0; i < general.names.size(); ++i) {
      assert(expected[i] == got[i]);
      if (expected[i]) assert(expected[i]->data() == got[i]->data());
    }
  }
}

void predicate_images() {
  // Exercise every bit of all four words, including both sides of each
  // 64-bit boundary, and both JIT scratch sizes. Inputs may contain NUL.
  auto source = R"([\x00\x3f\x40\x7f\x80\xbf\xc0\xff])"sv;
  for (auto length : {1, 2, 8, 64, 65, 96, 127, 128}) {
    auto pattern = std::string(source) + "{" + std::to_string(length) + "}!";
    auto re = rexc::bytes::compile(pattern);
    auto portable = rexc::bytes::compile(pattern, rexc::no_jit);
    assert(re && portable);
    if (length < 127 && std::getenv("REXC_REQUIRE_JIT"))
      assert(re->jit_status() == rexc::JitStatus::ready);
    std::string text(length, '\0');
    text += '!';
    for (int byte = 0; byte < 256; ++byte) {
      text[length / 2] = static_cast<char>(byte);
      bool accepted = byte % 64 == 0 || byte % 64 == 63;
      assert(re->test(text) == accepted && portable->test(text) == accepted);
      assert(re->contains(text) == accepted);
      assert(bool(re->prefix(text)) == accepted);
      assert(bool(portable->search(text)) == accepted);
      assert(!re->test(std::string_view(text).substr(1)));
    }
  }
  auto anchored = rexc::bytes::compile(R"(^.(?<key>ab)(x|y))");
  assert(anchored && anchored->prefix("!aby!")["key"] == "ab");
  assert(!anchored->search("\naby") && !anchored->search("!aby", 1));
  assert(!anchored->test("!aby!") && anchored->test("!aby"));
  assert(anchored->match("!abx")[2] == "x");
  // A span scanner can defer the full-test DFA. Its end assertion must
  // survive the private copy, and the portable plan must agree.
  for (bool jit : {false, true}) {
    auto suffix = jit ? rexc::bytes::compile("[ab]*bc$")
                      : rexc::bytes::compile("[ab]*bc$", rexc::no_jit);
    assert(suffix && suffix->search("!abc").view() == "abc");
    assert(suffix->test("abc") && !suffix->test("abc!"));
    assert(suffix->match("abc") && !suffix->prefix("abc!"));
    auto window =
        jit ? rexc::bytes::compile(".{0,3}(?<key>a|ab|abc)")
            : rexc::bytes::compile(".{0,3}(?<key>a|ab|abc)", rexc::no_jit);
    assert(window && window->match("xyabc")["key"] == "abc");
    assert(window->prefix("xyabc")["key"] == "a");
  }
  auto literal = rexc::bytes::compile("sample");
  assert(literal && literal->find_all("sample sample").count() == 2);
  assert(rexc::diagnostics::code_size(*literal) == 0);
  std::thread reader([copy = *literal] {
    for (int i = 0; i < 100; ++i)
      assert(copy.prefix("sample!") && copy.search("!sample", 1));
  });
  assert(literal->test("sample") && !literal->test("sample!"));
  reader.join();
}

void slab_slots() {
#ifdef REXC_DETAIL_NATIVE
  using namespace rexc::detail::pages;
  // Model the small MAP_JIT slots even on hosts with page-sized slots.
  // No executable permissions are needed to exercise the bitmap.
  Slab slots;
  auto memory = std::make_unique_for_overwrite<unsigned char[]>(slab_size);
  slots.base = memory.get();
  slots.unit = quantum;
  const auto end = slab_size / quantum;
  assert(!slots.acquire(0) && !slots.acquire(mapping_size + 1));
  auto* start = slots.acquire(63 * quantum);
  auto* middle = slots.acquire(mapping_size);
  auto* last = slots.acquire(1);
  assert(start == slots.base && middle == start + 63 * quantum);
  assert(last == middle + mapping_size);
  slots.recycle(middle, mapping_size);
  assert(slots.acquire(mapping_size) == middle);
  slots.recycle(start, 63 * quantum);
  slots.recycle(last, 1);
  slots.recycle(middle, mapping_size);
  for (auto word : slots.occupied) assert(!word);

  std::fill_n(slots.occupied, std::size(slots.occupied), ~std::uint64_t{0});
  // Only a run starting before the hint can span this free region.
  slots.recycle(slots.base + 61 * quantum, 64 * quantum);
  slots.hint = 64;
  assert(slots.acquire(64 * quantum) == slots.base + 61 * quantum);
  assert(!slots.acquire(1));
  slots.recycle(slots.base + (end - 1) * quantum, 1);
  slots.recycle(slots.base, 1);
  slots.hint = end - 1;
  assert(!slots.acquire(2 * quantum));
  assert(slots.acquire(1) == slots.base + (end - 1) * quantum);
  assert(slots.acquire(1) == slots.base);
  assert(!slots.acquire(1));
#endif
}

void bounds() {
#if defined(__APPLE__) || defined(__linux__)
  auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  auto* data = static_cast<char*>(mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANON, -1, 0));
  assert(data != MAP_FAILED);
  assert(mprotect(data + page, page, PROT_NONE) == 0);
  auto split = rexc::bytes::compile(R"(^([a-z]+):([0-9]*))", rexc::no_jit);
  assert(split);
  for (size_t n = 2; n <= 34; ++n) {
    auto* start = data + page - n;
    for (size_t colon = 1; colon < n; ++colon) {
      std::fill_n(start, colon, 'x');
      start[colon] = ':';
      std::fill(start + colon + 1, start + n, '7');
      std::string_view input(start, n);
      auto m = split->match(input);
      assert(m && m[1] == input.substr(0, colon));
      assert(m[2] == input.substr(colon + 1) &&
             m[2]->data() == start + colon + 1);
      for (size_t i = colon + 1; i < n; ++i) {
        start[i] = '!';
        auto prefix = split->prefix(input);
        assert(prefix && prefix.view() == input.substr(0, i));
        start[i] = '7';
      }
    }
  }
  for (bool negated : {false, true}) {
    auto pattern = negated ? R"(^([^\xe7]+))" : R"(^([\x00-\x3f\x81-\xff]+))";
    auto re = rexc::bytes::compile(pattern);
    auto portable = rexc::bytes::compile(pattern, rexc::no_jit);
    assert(re && portable);
    if (std::getenv("REXC_REQUIRE_JIT"))
      assert(re->jit_status() == rexc::JitStatus::ready);
    for (size_t n = 1; n <= 130; ++n) {
      auto* start = data + page - n;
      for (size_t i = 0; i < n; ++i)
        start[i] = static_cast<char>(i % 2 ? 0xff : 0);
      std::string_view s(start, n);
      assert(re->prefix(s)[1] == s && portable->prefix(s)[1] == s);
      for (size_t i = 0; i < n; ++i) {
        auto old = start[i];
        start[i] = static_cast<char>(negated ? 0xe7 : i % 2 ? 0x40 : 0x80);
        auto hit = re->prefix(s);
        assert(bool(hit) == (i != 0));
        if (i) assert(hit[1] == s.substr(0, i) && hit[1]->data() == start);
        auto other = portable->prefix(s);
        assert(other[1] == hit[1]);
        if (i) assert(other[1]->data() == start);
        start[i] = old;
      }
    }
  }
  // End every view at a guard page. The first scalar byte and the
  // vectorized loop must agree on unsigned bytes and exact tag offsets.
  auto field = rexc::bytes::compile(R"(^([\x40-\xe1]+))");
  assert(field);
  if (std::getenv("REXC_REQUIRE_JIT"))
    assert(field->jit_status() == rexc::JitStatus::ready);
  for (size_t n = 1; n <= 130; ++n) {
    auto* start = data + page - n;
    std::fill_n(start, n, static_cast<char>(0xe1));
    std::string_view s(start, n);
    auto captured = field->prefix(s);
    assert(captured && captured[1] == s && captured[1]->data() == start);
    for (size_t i = 0; i < n; ++i) {
      auto old = start[i];
      start[i] = static_cast<char>(i % 2 ? 0x3f : 0xe2);
      auto prefix = field->prefix(s);
      assert(bool(prefix) == (i != 0));
      if (i) assert(prefix[1] == s.substr(0, i));
      start[i] = old;
    }
    for (size_t i = 0; i < n; ++i)
      start[i] = static_cast<char>(i % 3 ? 128 + i : 0);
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

void tagged_intervals() {
  // Reach the last packed row and grow the code buffer mid-emission.
  std::string expression = "^(", value;
  for (int i = 0; i < 16; ++i) {
    if (i) {
      expression += ':';
      value += ':';
    }
    expression += '[';
    expression += char('a' + i);
    expression += char('A' + i);
    expression += "]+";
    value.append(67, char('a' + i));
  }
  expression += ")$";
  auto chain = rexc::bytes::compile(expression);
  assert(chain && chain->match(value)[1] == value);
#if defined(REXC_DETAIL_NEON) || defined(REXC_DETAIL_AVX2)
  if (std::getenv("REXC_REQUIRE_JIT"))
    assert(rexc::diagnostics::code_size(*chain) >
           rexc::detail::KernelCode::inline_bytes);
#endif
  compare(expression, value);
  value[value.size() - 25] = 'a';
  compare(expression, value);
  assert(!chain->match(value));
  // Test scalar immediate operands at both ends of the unsigned byte
  // domain, plus the full 256-byte interval and noncontiguous fallback.
  for (auto pattern : {R"(^([\x00-\x7f]+))", R"(^([\x81-\xff]+))",
                       R"(^([\x00-\xff]+))", R"(^([\x00-\x70\x80-\xff]+))"}) {
    auto native = rexc::bytes::compile(pattern);
    auto reference = rexc::bytes::compile(pattern, rexc::no_jit);
    assert(native && reference);
    if (std::getenv("REXC_REQUIRE_JIT"))
      assert(native->jit_status() == rexc::JitStatus::ready);
    for (int byte = 0; byte < 256; ++byte) {
      std::string input(131, static_cast<char>(byte));
      for (size_t n : {1, 2, 15, 16, 17, 32, 64, 65, 130, 131}) {
        auto s = std::string_view(input).substr(0, n);
        auto a = native->prefix(s);
        auto b = reference->prefix(s);
        assert(bool(a) == bool(b) && a[1] == b[1]);
      }
    }
  }
  // Optional predicates must not consume a second matching byte.
  for (auto text : {"!", "a!", "aa!", "Z!", "9!", "09!"})
    compare(R"(^([a-z]?)([0-9]?)!$)", text);
}

void native_loops() {
  using namespace rexc::detail;
  // Exercise both branch orders, a self-loop, and absorbing accept/reject
  // states. Include the exact interval endpoints and the empty input.
  for (unsigned loop : {0u, 3u}) {
    Program p;
    p.width = 4;
    for (int i = 0; i < 256; ++i) p.classes[i] = i / 64;
    p.rows = {{false}, {true}, {false}};
    p.edges = {1, 2, 1, 2, 1, 1, 1, 1, 2, 2, 2, 2};
    p.edges[loop] = 0;
    Native native;
    native.build(p, Direct{});
    if (!native.get()) {
      assert(!std::getenv("REXC_REQUIRE_JIT"));
      continue;
    }
    assert(!native.get()("", 0));
    std::string s(64, static_cast<char>(loop * 64));
    for (int byte = 0; byte < 256; ++byte) {
      s[32] = static_cast<char>(byte);
      assert(native.get()(s.data(), s.size()) == (p.edges[byte / 64] == 1));
    }
  }

  // A discontiguous class must not skip a hole inside its bounding range.
  for (bool hole : {false, true}) {
    Program p;
    for (int c = 0; c < 256; ++c)
      p.classes[c] = c >= 64 && c <= 225 && !(hole && c == 120);
    unsigned char id = 1;
    HotLoops::Entry entry;
    entry.build(p, &id, 1);
    if (!entry.kernel.image) {
      assert(!std::getenv("REXC_REQUIRE_JIT"));
      continue;
    }
    // Check every transition between scalar, 16-byte and 32-byte
    // tails. Multiple rejections must report the first bad lane.
    std::string s(129, 'a');
    for (size_t length = 0; length <= s.size(); ++length) {
      auto view = std::string_view(s).substr(0, length);
      for (size_t cut = length;; --cut) {
        assert(entry.kernel(view, entry.members[0]) == cut);
        if (!cut) break;
        s[cut - 1] = '!';
      }
      std::fill_n(s.begin(), length, 'a');
    }
    for (int byte = 0; byte < 256; ++byte) {
      auto pos = 16 + byte % 32;
      s[pos] = static_cast<char>(byte);
      auto expected = p.classes[byte] ? s.size() : size_t(pos);
      assert(entry.kernel(s, entry.members[0]) == expected);
      s[pos] = 'a';
    }
  }
}

void dynamic_paths() {
  using namespace rexc::detail;
  // The full-test fallback follows capture saves as epsilon edges.
  for (auto pat : {R"(\b(?:(?<x>\w{2})|(\w{3}))\b)", R"(^([ab]{3})\b)"}) {
    auto portable = rexc::bytes::compile(pat, rexc::no_jit);
    assert(portable);
    for (auto text : {"", "aa", "abba", "aba", "aa ", "aba!"})
      assert(portable->test(text) == bool(portable->match(text)));
  }
  for (auto pat :
       {"", "^", "$", "^$", "(a{0})", "^()()$", "a*",
        R"(\b(?:(?<x>\w{2})|(\w{3}))\b)", "^[ab]{5}(x)\\b", "[a-c][^a-x]{5}!",
        "[A-Z].*123456789abcdef[a-z]+", ".123456789abcdef[a-z]+[A-Z]"}) {
    for (auto text : {"", "a", "aaaa", "aaz", " aa zzz ", "bzzzzy!", "ababax!",
                      "X123456789abcdefaZ", "X123456789abcdefa"})
      compare(pat, text);
  }
  for (auto pat : {"", "()", "^", "$", "^$"}) {
    auto re = rexc::bytes::compile(pat);
    assert(re && re->test("") && !re->test("a"));
    assert(rexc::diagnostics::code_size(*re) == 0);
    auto text = "abc"sv;
    auto count = pat == "^$"sv ? 0u : pat == "^"sv || pat == "$"sv ? 1u : 4u;
    assert(re->find_all(text).count() == count);
    (void)re->jit_status();
    assert(re->find_all(text).count() == count);
    auto hit = re->search(text, 1);
    assert(bool(hit) == (pat[0] != '^'));
    if (hit) assert(hit.view().data() == text.data() + (pat == "$"sv ? 3 : 1));
  }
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
  // A prefix-filtered search and a full test materialize independent
  // tables. The portable path must preserve the same branch priorities.
  constexpr auto pair =
      R"(abc(?:[ x]*.+[ x]*){0,6}xyz|xyz(?:[ x]*.+[ x]*){0,6}abc)";
  for (bool jit : {false, true}) {
    auto re = jit ? rexc::bytes::compile(pair)
                  : rexc::bytes::compile(pair, rexc::no_jit);
    assert(re && re->search("!abcxyz!").view() == "abcxyz");
    assert(rexc::diagnostics::code_size(*re) == 0);
    std::thread scan([r = *re] {
      for (int i = 0; i < 64; ++i) {
        auto s = "xyz123abc\nabc123xyz"sv;
        assert(r.search(s).view() == "xyz123abc");
        assert(r.search(s, 1).view() == "abc123xyz");
        assert(r.find_all(s).count() == 2);
      }
    });
    assert(re->test("abcxyz") && !re->test("!abcxyz"));
    assert(re->match("xyz123abc") && !re->match("xyz123abc!"));
    assert(re->prefix("abc123xyz!").view() == "abc123xyz");
    scan.join();
  }
  // Capture searches can run independently of the Boolean verifier.
  auto branch = rexc::bytes::compile(R"(^((aaa)|(aa))$)");
  assert(branch && branch->search("aaa")[2] == "aaa");
  assert(rexc::diagnostics::code_size(*branch) == 0);
  std::thread reader([re = *branch] {
    for (int i = 0; i < 64; ++i) {
      auto hit = re.search("aa");
      assert(hit[1] == "aa" && !hit[2] && hit[3] == "aa");
    }
  });
  assert(branch->test("aaa") && !branch->test("aaaa"));
  reader.join();
  if (std::getenv("REXC_REQUIRE_JIT"))
    assert(rexc::diagnostics::code_size(*branch) > 0);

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
  slab_slots();
  predicate_images();
  native_loops();
  tagged_intervals();
  dynamic_paths();
  // One-byte unions, fixed boundary cuts, and complete delimited scans
  // must agree with the unfused graph for every execution mode.
  for (auto pattern : {R"(^ab(?<last>c|d|[ef]))",
                       R"(^.b(c|d)*$)",
                       R"(^(a|bc)(d|e))",
                       R"(.{0,3}(?<key>a|ab|abc))",
                       R"([ab]{1,2}(b|bc))",
                       R"(^ab[bc]*$)",
                       R"(^.b[ab]*$)",
                       R"([ab]*bc$)",
                       R"(abc[de]*$)",
                       R"(\b\w+\s+abc\s+\w+\b)",
                       R"(\b\w+bc\b)",
                       R"(\b(ab|a)\b|\d+)",
                       R"((?i:abc|bce)|ab[cd]+)",
                       R"((?i:ab)c(?i:DE)?)",
                       R"((?i:abcd){2}ef)",
                       R"(^.[abc](?<last>c|d))",
                       R"(^([a-z]{2})([0-9])\b)",
                       R"([ab]*ab[abc]*)",
                       R"(\b\w+\b)",
                       R"([#][^#]{0,4}[!.][#])",
                       R"(<[a-z]{0,4}xyz>)",
                       R"((?:ab|cd|ef|gh|ij|kl|mn|op|qr)+(.*=.+))"}) {
    for (auto s :
         {"",           "a",        "abc",         "aabc",    "abcd",
          "abf",        "abcccd",   "bce",         "az4",     "az4!",
          "az4b",       "!abc",     " abc ",       "x abc y", "Abc",
          "ABcDE",      "ABCDef",   "ABCDabcdef",  "#abc!#",  "#.!#",
          "#abcd.#",    "#abcde!#", "#.#x",        "<xyz>",   "<abcdxyz>!",
          "<abcdexyz>", "abcd=x",   "xxopab=value"})
      compare(pattern, s);
  }
  for (auto pattern :
       {R"(^(a?)(b+))", R"(^([a-z]+) ([0-9]+)$)", R"(^(a*?)(b+)$)",
        R"(^(a+?)(b*))", R"(^(a?)(ab))", R"(^(a)(b)(c)(d)(e)(f)(g)(h+)$)"}) {
    for (auto input : {"", "b", "ab", "abb!", "aaab", "word 42", "word 42!",
                       "abcdefgh", "abcdefghhh", "abcdefghh!"})
      compare(pattern, input);
  }
  // A successful anchored kernel needs no auxiliary DFA or field tables.
  if (std::getenv("REXC_REQUIRE_JIT")) {
    // Wide anchored chains use OnePass. Only its portable interpreter
    // needs the lookahead and byte-run tables.
    constexpr auto wide =
        R"(^([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*)$)";
    rexc::detail::Compiled native(wide, true), portable(wide, false);
    assert(native.one_pass && native.one_pass->native);
    assert(native.one_pass->first.empty() && native.one_pass->runs.empty());
    assert(!native.verifier().get() && !native.native_size());
    assert(portable.one_pass && !portable.one_pass->native);
    assert(!portable.one_pass->first.empty() &&
           !portable.one_pass->runs.empty());
    for (auto pattern : {R"(^(a?)(b+))", R"(^([a-z]+) ([0-9]+)$)"}) {
      rexc::detail::Compiled plan(pattern, true);
      assert(plan.chain && plan.chain->native && plan.chain->fields.empty());
      assert(plan.program.rows.empty() && plan.program.edges.empty());
      assert(!plan.one_pass && !plan.large);
    }
  }
  for (auto pattern : {R"(^ *(\w+) +(\w+) +(\w+))", R"(^([a-z]+):([0-9]*))",
                       R"(^((a*)b+)(c*))", R"(^([a-z]+?))", R"(^(a+)(ab))"}) {
    for (auto subject : {"", "a", "aab", "aabbbccc!", "a:", "abc:123",
                         "abc:123!", "  a b c", "a b c!"})
      compare(pattern, subject);
  }
  for (bool jit : {false, true}) {
    auto pattern = R"(^(?<key>[a-z]+):(?<value>[0-9]*))";
    auto re = jit ? rexc::bytes::compile(pattern)
                  : rexc::bytes::compile(pattern, rexc::no_jit);
    assert(re && !re->test("abc:42!") && re->test("abc:42"));
    assert(re->contains("abc:42!") && !re->search("abc:42!", 1));
    assert(re->prefix("a:!")["value"] == "");
    assert(!re->match("a:!") && re->match("a:")["key"] == "a");
    auto hits = re->find_all("abc:42!def:7");
    auto it = hits.begin();
    auto copy = *it;
    assert(++it == hits.end());
    assert(copy["value"] == "42" && copy["key"] == "abc");
    if (jit && std::getenv("REXC_REQUIRE_JIT"))
      assert(re->jit_status() == rexc::JitStatus::ready);
  }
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
  assert(it == links.end());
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

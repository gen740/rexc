#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdlib>
#include <new>
#include <rexc/rexc.hh>
#include <rexc/unicode_static.hh>

static std::size_t allocations;

void* operator new(std::size_t n) {
  ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}

void operator delete(void* p) noexcept { std::free(p); }

void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
  auto start = allocations;
  constexpr auto unicode = rexc::unicode::regex<R"(\b(\pL+)\b)">;
  size_t words = 0;
  for (auto m : unicode.find_all("cat 猫 Ελληνικά")) {
    assert(m[1] == m.view());
    ++words;
  }
  assert(words == 3 && allocations == start);
  constexpr auto static_wide = rexc::regex<
      "()()()()()()()()()()()()()()()()"
      "()()()()()()()()()()()()()()()()(?<tail>a+)">;
  for (auto m : static_wide.find_all("aaa!aaa")) assert(m[33] == "aaa");
  assert(allocations == start);
  auto direct = rexc::compile("ERROR-[0-9]{4}");
  assert(direct && direct->search("msg ERROR-1234"));
  assert(allocations - start == 1);  // shared ownership only

  constexpr auto small = rexc::regex<"(?<a>a+)(b+)">;
  auto dynamic = rexc::compile("(?<a>a+)(b+)");
  auto many = rexc::compile("(a)(b)(c)(d)(e)(f)(g)(h)(i+)");
  rexc::Captures caps;
  assert(many->search("abcdefghi", caps));
  std::string long_input(1024, 'x');
  long_input += " abac singing Holms";
  auto ambiguous = rexc::compile("(?:ab|a)+c|ab");
  auto choices = rexc::compile("Sherlock|Holms|Watson|Adler");
  assert(choices);
  auto word = rexc::compile("abc");
  auto letters = rexc::compile("[abcdw]");
  auto mail = rexc::compile(R"([\w\.+-]+@[\w\.-]+\.[\w\.-]+)");
  assert(word && letters && mail);
  auto suffix = rexc::compile("[a-z]+ing");
  auto context = rexc::compile(R"(\w+\s+Holms)");
  auto upper = rexc::compile("Holms");
  auto address = rexc::compile(R"((?:[01]?[0-9][0-9]?\.){3}[0-9]+)");
  assert(suffix && context && upper && address);
  auto wide = rexc::compile("(?<a>a{256,300}?)(b+|c)");
  std::string record = std::string(280, 'a') + "bb";
  rexc::Captures extra;
  assert(wide->search(record, extra));
  auto span_matcher = rexc::compile("([ab]*?)+!");
  auto branches = rexc::compile("(a+)|(b+)");
  assert(span_matcher && branches);
  auto spans_only = rexc::compile("([ab]{1,80}://[a-z]+)");
  assert(spans_only);
  auto scan = [&]() {
    size_t count = 0;
    spans_only->for_each_span("a://b bb://c", [&](auto) { ++count; });
    assert(count == 2);
  };
  scan();
  auto before = allocations;
  scan();
  assert(span_matcher->match("abba!")[1] == "abba");
  assert(branches->match("bb")[2] == "bb");
  assert(suffix->search(long_input).view() == "singing");
  assert(context->search(long_input).view() == "singing Holms");
  assert(upper->search(long_input).view() == "Holms");
  assert(address->search("11.22.33.44").view() == "11.22.33.44");
  assert(mail->search("no@host abc@host.tld").view() == "abc@host.tld");
  size_t spans = 0;
  for (auto m : word->find_all("abcabc")) spans += m.view().size();
  for (auto m : letters->find_all("abcabc")) spans += m.view().size();
  assert(spans == 12);
  assert(choices->search(long_input).view() == "Holms");
  assert(rexc::regex<"Sherlock|Holms|Watson|Adler">.search(long_input).view() ==
         "Holms");
  assert(ambiguous->search(long_input).view() == "abac");
  assert(rexc::regex<"(?:ab|a)+c|ab">.search(long_input).view() == "abac");
  assert(rexc::regex<"[a-z]+ing">.search(long_input).view() == "singing");
  assert(rexc::regex<"Sher[a-z]+|Hol[a-z]+">.search(long_input).view() ==
         "Holms");
  for (int i = 0; i < 100; ++i) {
    assert(wide->search(record, extra)[2] == "bb");
    assert(small.test("aaab"));
    assert(small.match("aaab").group<"a">() == "aaa");
    assert(dynamic->test("aaab"));
    assert(dynamic->search("!aaab")["a"] == "aaa");
    assert(many->search("abcdefghii", caps)[9] == "ii");
    for (auto m : dynamic->find_all("ab!ab")) assert(m[2] == "b");
    for (auto m : small.find_all("ab!ab")) assert(m[2] == "b");
  }
  assert(allocations == before);
  // The thread banks are reused after warm-up. Returned captures and
  // a copied iterator must remain independent of subsequent increments.
  auto records = rexc::compile("(?<k>[ab])()()()()()()()()x{260}");
  std::string text;
  for (int i = 0; i < 20; ++i)
    text += std::string(1, i % 2 ? 'b' : 'a') + std::string(260, 'x');
  auto range = records->find_all(text);
  auto it = range.begin();
  auto first = *it;
  ++it;
  auto second = it;
  assert((*it)["k"] == "b");
  auto warm = allocations;
  for (int i = 2; i < 20; ++i) {
    ++it;
    assert((*it)["k"] == (i % 2 ? "b" : "a"));
    assert((*it)[9]->empty());
  }
  ++it;
  assert(it == range.end());
  assert(allocations == warm);
  assert(first["k"] == "a" && (*second)["k"] == "b");
  ++second;
  assert((*second)["k"] == "a");
}

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
static std::size_t allocations;
static std::size_t requested;

static void* measured_allocate(std::size_t n) {
  ++allocations;
  requested += n;
  return std::malloc(n);
}

#define REXC_MALLOC(n) ::measured_allocate(n)
#define REXC_FREE(p) std::free(p)
#include <rexc/bytes.hh>
#include <rexc/static.hh>

void* operator new(std::size_t n) {
  ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}

void operator delete(void* p) noexcept { std::free(p); }

void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
  auto start = allocations;
  {
    rexc::detail::Names unnamed;
    while (unnamed.size() < unnamed.capacity) unnamed.push_back({});
    assert(!unnamed[unnamed.captures()].length && allocations == start);
  }
  constexpr auto unicode = rexc::regex<R"(\b(\pL+)\b)">;
  size_t words = 0;
  for (auto m : unicode.find_all("cat 猫 Ελληνικά")) {
    assert(m[1] == m.view());
    ++words;
  }
  assert(unicode.find_all("cat 猫 Ελληνικά").count() == 3);
  assert(words == 3 && allocations == start);
  std::array<char, 8192> run;
  run.fill('j');
  run[run.size() - 2] = '_';
  std::string_view input(run.data(), run.size());
  constexpr auto joined = rexc::regex<R"(\p{L}+_\p{L}+)">;
  assert(joined.search(input).view() == input && joined.test(input));
  assert(allocations == start);
  constexpr auto bounded = rexc::regex<R"((?i)\bCAFÉ\b)">;
  assert(bounded.search("☃café🐇").view() == "café");
  assert(!bounded.search("Ωcafé"));
  assert(allocations == start);
  constexpr auto static_wide = rexc::bytes::regex<
      "()()()()()()()()()()()()()()()()"
      "()()()()()()()()()()()()()()()()(?<tail>a+)">;
  for (auto m : static_wide.find_all("aaa!aaa")) assert(m[33] == "aaa");
  assert(allocations == start);
  auto anchored = rexc::bytes::compile("(?m)^([a-z]+)$");
  assert(anchored);
  start = allocations;
  assert(anchored->search("1\ncat\n")[1] == "cat");
  assert(allocations == start);
  // Include the shared owner. Leave some headroom for different ABIs.
  constexpr size_t fixed_budget = 1536;
  auto bytes = requested;
  auto direct = rexc::bytes::compile("ERROR-[0-9]{4}");
  assert(direct && direct->search("msg ERROR-1234"));
  assert(allocations - start == 1);  // shared ownership only
  assert(requested - bytes <= fixed_budget);

  // The concatenated capture names fit inside the owned pattern.
  start = allocations;
  bytes = requested;
  auto names =
      rexc::bytes::compile(R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))");
  assert(names && names->match("2026-12-14")["month"] == "12");
  assert(allocations - start == 1);
  assert(requested - bytes <= fixed_budget);

  constexpr auto small = rexc::bytes::regex<"(?<a>a+)(b+)">;
  auto dynamic = rexc::bytes::compile("(?<a>a+)(b+)");
  auto many = rexc::bytes::compile("(a)(b)(c)(d)(e)(f)(g)(h)(i+)");
  rexc::bytes::Captures caps;
  assert(many->search("abcdefghi", caps));
  std::string long_input(1024, 'x');
  long_input += " abac singing Holms";
  auto ambiguous = rexc::bytes::compile("(?:ab|a)+c|ab");
  auto choices = rexc::bytes::compile("Sherlock|Holms|Watson|Adler");
  assert(choices);
  auto word = rexc::bytes::compile("abc");
  auto letters = rexc::bytes::compile("[abcdw]");
  auto mail = rexc::bytes::compile(R"([\w\.+-]+@[\w\.-]+\.[\w\.-]+)");
  assert(word && letters && mail);
  auto suffix = rexc::bytes::compile("[a-z]+ing");
  auto context = rexc::bytes::compile(R"(\w+\s+Holms)");
  auto separated = rexc::bytes::compile("[a-z]+[ ]+H");
  auto upper = rexc::bytes::compile("Holms");
  auto address = rexc::bytes::compile(R"((?:[01]?[0-9][0-9]?\.){3}[0-9]+)");
  assert(suffix && context && separated && upper && address);
  auto wide = rexc::bytes::compile("(?<a>a{256,300}?)(b+|c)");
  std::string record = std::string(280, 'a') + "bb";
  rexc::bytes::Captures extra;
  assert(wide->search(record, extra));
  auto span_matcher = rexc::bytes::compile("([ab]*?)+!");
  auto lazy_fields = rexc::bytes::compile("(.+?,){8}!");
  auto branches = rexc::bytes::compile("(a+)|(b+)");
  assert(span_matcher && lazy_fields && branches);
  auto records_with_group = rexc::bytes::compile("([ab]{1,80}://[a-z]+)");
  assert(records_with_group);
  auto scan = [&]() {
    size_t count = 0;
    for (const auto& result : records_with_group->find_all("a://b bb://c")) {
      assert(result[1] == result.view());
      ++count;
    }
    assert(count == 2);
  };
  scan();
  auto fields =
      rexc::bytes::compile("^([a-z]+);(b);(c);(d);(e);(f);(g);(h);(i);(j)$");
  auto filtered = rexc::bytes::compile(R"((\s*)# *([a-z]+))");
  assert(fields && filtered);
  auto before = allocations;
  assert(!filtered->contains("a line without a comment"));
  assert(!filtered->find_all("a line without a comment").count());
  assert(fields->contains("a;b;c;d;e;f;g;h;i;j"));
  auto wide_range = fields->find_all("a;b;c;d;e;f;g;h;i;j");
  auto saved = *wide_range.begin();
  assert(saved[10] == "j" && wide_range.count() == 1);
  assert(letters->find_all(long_input).count() > 0);
  assert(records_with_group->find_all("a://b bb://c").count() == 2);
  scan();
  assert(span_matcher->match("abba!")[1] == "abba");
  assert(lazy_fields->match("a,b,c,d,e,f,g,h,!")[1] == "h,");
  assert(!lazy_fields->match("a,b,c,d,e,f,g,h,?"));
  assert(branches->match("bb")[2] == "bb");
  assert(suffix->search(long_input).view() == "singing");
  assert(context->search(long_input).view() == "singing Holms");
  // A one-byte delimiter uses the sequence walker even on SIMD hosts.
  assert(separated->search(long_input).view() == "singing H");
  assert(upper->search(long_input).view() == "Holms");
  assert(address->search("11.22.33.44").view() == "11.22.33.44");
  assert(mail->search("no@host abc@host.tld").view() == "abc@host.tld");
  size_t spans = 0;
  for (auto m : word->find_all("abcabc")) spans += m.view().size();
  for (auto m : letters->find_all("abcabc")) spans += m.view().size();
  assert(spans == 12);
  assert(choices->search(long_input).view() == "Holms");
  assert(
      rexc::bytes::regex<"Sherlock|Holms|Watson|Adler">.search(long_input).view() ==
      "Holms");
  assert(ambiguous->search(long_input).view() == "abac");
  assert(rexc::bytes::regex<"(?:ab|a)+c|ab">.search(long_input).view() ==
         "abac");
  assert(rexc::bytes::regex<"[a-z]+ing">.search(long_input).view() == "singing");
  assert(rexc::bytes::regex<"Sher[a-z]+|Hol[a-z]+">.search(long_input).view() ==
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
  auto records = rexc::bytes::compile("(?<k>[ab])()()()()()()()()x{260}");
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

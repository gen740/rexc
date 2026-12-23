#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <rexc/bytes.hh>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../bench/edges/byte_cases.hh"

namespace {

using namespace rexc::detail;

static_assert(rexc::bytes::regex<R"(X[a-z]{2,6}?!)">.test("Xabcdef!"));
static_assert(!rexc::bytes::regex<R"(X[a-z]{2,6}?!)">.test("Xa!"));
static_assert(
    rexc::bytes::regex<R"(X[a-z]{2,6}?!)">.search("!Xabcdefgh! Xab!").view() ==
    "Xab!");
static_assert(
    rexc::bytes::regex<R"(\b\d{2,4}\b)">.find_all("1 a12 34 567 89001").count() ==
    2);

template <rexc::Literal P>
void static_agrees(const auto& inputs) {
  constexpr auto fixed = rexc::bytes::regex<P>;
  auto dynamic = rexc::bytes::compile(P.view(), rexc::no_jit);
  assert(dynamic);
  for (View s : inputs) {
    auto same = [&](const auto& a, const auto& b) {
      for (size_t i = 0; i <= fixed.capture_count(); ++i) {
        assert(a[i] == b[i]);
        assert(!a[i] || a[i]->data() == b[i]->data());
      }
    };
    assert(fixed.test(s) == dynamic->test(s));
    same(fixed.match(s), dynamic->match(s));
    same(fixed.prefix(s), dynamic->prefix(s));
    for (size_t pos :
         {size_t{0}, size_t{1}, s.size() / 2, s.size(), s.size() + 1})
      same(fixed.search(s, pos), dynamic->search(s, pos));
    assert(fixed.find_all(s).count() == dynamic->find_all(s).count());
  }
}

// Use the ordered Thompson threads without scan plans as an independent
// oracle. Check the actual capture addresses, including repeated subviews.
size_t comparisons = 0;

void check(View pattern, const auto& inputs) {
  Compiler compiler{pattern, true};
  compiler.parse();
  const auto& p = compiler.p;
  assert(p.names.size() <= Names::compact);
  auto jit = rexc::bytes::compile(pattern);
  auto portable = rexc::bytes::compile(pattern, rexc::no_jit);
  assert(jit && portable);
  std::vector<size_t> scratch;
  ByteWitness filter;
  filter.build(p);
  CountDfa rows;
  for (View s : inputs) {
    auto fail = [&](View op, size_t pos) {
      std::cerr << op << " mismatch on " << pattern << " at " << pos << " in "
                << s.size() << " bytes\n";
      std::abort();
    };
    size_t count = 0;
    auto x = jit->find_all(s);
    auto y = portable->find_all(s);
    auto j = x.begin(), k = y.begin();
    size_t pos = 0;
    for (;;) {
      Capture want[Names::compact]{};
      LargePlan::threads(p, s, Mode::search, pos, want, scratch,
                         LargePlan::Bytes{p});
      auto compare = [&](const auto& hit) {
        for (size_t i = 0; i < p.names.size(); ++i)
          if (hit[i] != want[i] ||
              (want[i] && hit[i]->data() != want[i]->data()))
            fail("capture", pos);
      };
      if (!pos) {
        if (want[0] && (filter.candidate(p, s, false) >
                            size_t(want[0]->data() - s.data()) ||
                        filter.candidate(p, s, true) == View::npos))
          fail("witness", pos);
        if (jit->contains(s) != bool(want[0]) ||
            portable->contains(s) != bool(want[0]))
          fail("contains", pos);
      }
      compare(jit->search(s, pos));
      compare(portable->search(s, pos));
      ++comparisons;
      if (!want[0]) break;
      if (j == x.end() || k == y.end()) fail("iterator stopped early", pos);
      compare(*j);
      compare(*k);
      ++j;
      ++k;
      ++count;
      pos = next_offset(s, *want[0]);
      if (pos == View::npos) break;
    }
    if (j != x.end() || k != y.end() || x.count() != count || y.count() != count)
      fail("range", pos);
    // The second traversal can use composed transitions on long inputs.
    if (s.size() >= 1024 && (x.count() != count || y.count() != count))
      fail("warm range", pos);
    if (s.size() >= 1024 && p.min_bytes && p.code.size() <= limit) {
      auto accepts = [&](int id, int c) { return p.sets[id].has(c); };
      auto restart = [&](size_t at) { return filter.restart(p, s, at); };
      // The ordered and fused count caches can be reused after a
      // Boolean query, including when the latter stopped partway
      // through a packed block. Both may decline a saturated cache.
      for (bool sparse : {false, true}) {
        if (sparse && !filter.sparse(p)) continue;
        auto any = rows.count<CountDfa::Query::contains>(p, s, accepts, 0,
                                                         restart, sparse);
        if (any && *any != bool(count)) fail("packed Boolean", pos);
        auto n = rows.count<CountDfa::Query::count>(p, s, accepts, 0, restart,
                                                    sparse);
        if (n && *n != count) fail("packed count", pos);
      }
    }
    for (auto mode : {Mode::prefix, Mode::full}) {
      Capture want[Names::compact]{};
      LargePlan::threads(p, s, mode, 0, want, scratch, LargePlan::Bytes{p});
      for (auto* re : {&*jit, &*portable}) {
        auto actual = mode == Mode::full ? re->match(s) : re->prefix(s);
        if (mode == Mode::full && re->test(s) != bool(want[0])) fail("test", 0);
        for (size_t i = 0; i < p.names.size(); ++i)
          if (actual[i] != want[i] ||
              (want[i] && actual[i]->data() != want[i]->data()))
            fail("anchor", 0);
      }
      ++comparisons;
    }
  }
}

void check_leading_runs() {
  constexpr std::array<View, 15> inputs{
      "",        "abcx",  "  abcx",    "  abcy", "abcc", " abbbx\nrest",
      "abdX",    "  aax", " abxzzz",   "a",      "abc",  "abccxy",
      " abcx\n", " xx",   "abcy\nabcx"};
  for (auto pattern : {R"(^\s*a([b-d]+)x$)", R"(^\s*a([b-d]+)x)",
                       R"(^\s*a([b-d]+)x?$)", R"(^\s*a([b-d]+)(?:x|y)$)",
                       R"(^\s*a([b-d]+)(?:x|)$)", R"(^\s*a([b-d]+)[xy]$)",
                       R"(^\s*a([b-d]+)(?m:x$))", R"((?m)^\s*a([b-d]+)x$)",
                       R"(^\s*a([b-d]+)(?:x$|y))", R"(^\s*a([b-d]+)x$|^abc)"})
    check(pattern, inputs);
}

void check_literal_choices() {
  // The first prefix is not necessarily the first full match. The same
  // starting byte also occurs immediately before another legal start.
  std::vector<std::string> subjects{"",     "a",    "xab",        "xabab",
                                    "xaab", "xxab", "xxabaxabab", "xabbxabab"};
  for (auto pattern :
       {"x(?:a|ab)(?:b|ab)", "x(?:ab|a)(?:ab|b)", "(?:x(?:a|ab)|a)(?:b|ab)",
        "x(?:a|ab)b(?:x|xy)", "x(?:a|ab)(?:b|ab)(?:a|ab)", "x(a|ab)(b|ab)",
        "x(?:a|ab)*b", "x(?:a|ab)??b", "x(?:a|ab)$", "x(?:a|ab)|",
        "x(?:a|ab)\\b"})
    check(pattern, subjects);
  static_agrees<"x(?:a|ab)(?:b|ab)">(subjects);
  static_agrees<"x(?:ab|a)(?:ab|b)">(subjects);

  // The last column lies beyond the first eight bytes. 'Q' and '1'
  // share a projected bit, and a legal pair can hide an interior miss.
  subjects.clear();
  for (unsigned i = 0; i <= 65; ++i) {
    std::string text(i, '.');
    text += "a10Q.b101 a101.bx01 a102.b10x";
    subjects.push_back(text);
    subjects.push_back(text + "a101.b102a102.b103");
  }
  check(R"((?:a101|a102)\.(?:b101|b102|b103))", subjects);
  static_agrees<R"((?:a101|a102)\.(?:b101|b102|b103))">(subjects);

  // Common delimiters can occur much more often than the words between
  // them. Try both an earlier, longer arm and an overlapping start.
  subjects.clear();
  for (unsigned i = 0; i <= 65; ++i) {
    std::string text(i, ']');
    text += "[INFO][warn][FAIL][INFO]";
    subjects.push_back(text);
    subjects.push_back(text + "[[WARN][CRIT][ERROR]");
  }
  check(R"(\[(?:WARN|ERROR|FATAL|CRIT)\])", subjects);
  static_agrees<R"(\[(?:WARN|ERROR|FATAL|CRIT)\])">(subjects);
  check("ab(?:cabc|c|cab|a)c",
        std::array<View, 4>{"abcabcc", "abcacc", "abccabcc", "aabcabcc"});

  // Every branch must cover the chosen displacement. Exercise duplicate
  // keys, a short alternative, and a false pair before a true match.
  subjects.clear();
  for (size_t n = 0; n <= 68; ++n) {
    auto pad = std::string(n, '.');
    subjects.push_back(pad + "tXm YEP fIN saw fox toy Tom");
    subjects.push_back(pad + "taM TO sAw ABC cAZ dEZ eOz gEX");
    subjects.push_back(pad + "TOM" + pad + "ta");
    subjects.push_back(pad + "to");
  }
  for (auto pattern : {"(?i)Tom|Saw|Fin", "(?i)Tom|Tam|Toy|Yep",
                       "(?i)Tom|Saw|To", "(?i)Tom|Saw|Fin|Fox|Caz|Dez|Eoz|Gex"})
    check(pattern, subjects);

  // Vary every final byte, including collisions in a five-bit projection.
  // Cross the compact list / dictionary boundary and every SIMD tail.
  subjects.clear();
  for (int c = 0; c < 256; ++c) {
    std::string text(c % 67, '.');
    text += "word10x word10";
    text += char(c);
    text += " word1";
    text += char(0xff);
    text += "1 ";
    text += char(0xff);
    text += "ord101";
    subjects.push_back(text);
    subjects.push_back(text + "word102word101");
  }
  std::string pattern;
  for (int n = 1; n <= 64; ++n) {
    if (n > 1) pattern += '|';
    pattern += "word" + std::to_string(100 + n);
    if (n == 2 || n == 3 || n == 8 || n == 9 || n == 10 || n == 64)
      check(pattern, subjects);
  }
  static_agrees<"word101|word102|word103">(subjects);

  // Independent positions must not be confused with a Cartesian product.
  // A common initial and a valid final byte need not occur in the same arm.
  check(
      "sectionAa|sectionBb|sectionCc|sectionDd|sectionEe|sectionFf|"
      "sectionGg|sectionHh|sectionIi",
      std::array<View, 5>{"sectionAb", "sectionIi", "sectionIAsectionBb",
                          "sectionAi", "sectionAaSectionHhsectionHh"});
  check(R"(tag\x00|tag\xff|tag\x80)",
        std::array<std::string, 3>{std::string("tag\0", 4), "tag\xff",
                                   "tagxtag\x80"});

  // A folded prefix is not proof that all edges are identical. Check
  // the exact fork at either side of the short-trie width limit.
  for (size_t width : {31, 32, 33}) {
    std::string stem(width - 3, 'x'), list;
    for (int i = 0; i < 10; ++i) {
      if (i) list += '|';
      list += (i % 2 ? "pA" : "pa") + stem + char('0' + i);
    }
    check(list,
          std::array<std::string, 4>{"pa" + stem + '9', "pA" + stem + '9',
                                     "pA" + stem + '0', "pa" + stem + '0'});
  }
}

}  // namespace

int main() {
  using namespace std::literals;
  check_literal_choices();
  check_leading_runs();
  {
    constexpr std::array<View, 8> inputs{
        "", "a", "cb", "ab", "cz", "xayzxabbbbbcza", "\xff\x00"sv, "a:3 b:17"};
    for (auto pattern : {"[ab]|[cy]z", "[ab][c-f]|[d-f][a-m]", "[a-z]+:[0-9]+",
                         R"([\x80-\xff]\x00|[a-z][0-9])"})
      check(pattern, inputs);
    auto fixed = rexc::bytes::compile("a{300}(b)(c)");
    std::string text = std::string(300, 'a') + "bc";
    assert(fixed);
    auto hit = fixed->search(text);
    assert(hit[1] == "b" && hit[1]->data() == text.data() + 300);
    assert(hit[2] == "c" && hit[2]->data() == text.data() + 301);
  }
  // These are storage guarantees for the shared tables and the actual
  // loads in static matchers. The plan types need no extra alignment.
  auto aligned = [](const void* data, size_t bytes) {
    assert(reinterpret_cast<std::uintptr_t>(data) % bytes == 0);
  };
  aligned(word_table.data(), table_alignment);
  aligned(ordinary_byte.data(), table_alignment);
  aligned(Bits::unpack.data(), table_alignment);
  aligned(letter_ranks.data(), 32);
  aligned(run_table<rexc::Literal{"[a-z]+"}>.member, 32);
  aligned(run_table<rexc::Literal{"[a-z]+"}>.masks, 32);
  aligned(suffix_table<rexc::Literal{"[a-z]+ing"}>.data(), table_alignment);
  for (int i = 0; i < 256; ++i) {
    assert(word_table[i] == word_bytes.has(i));
    assert(ordinary_byte[i] ==
           (View(R"(\^$.*+?[]{}()|)").find(char(i)) == View::npos));
  }
  // Exercise every position including overlapping tail packets.
  Bits members;
  members.set('k');
  members.set(0xff);
  for (size_t n = 0; n <= 97; ++n) {
    std::string s(n, 'k');
    if (n) s[n / 2] = static_cast<char>(0xff);
    assert(all_in_class(s.data(), n, members));
    for (size_t i = 0; i < n; ++i) {
      char old = s[i];
      s[i] = '!';
      assert(!all_in_class(s.data(), n, members));
      s[i] = old;
    }
  }

  // A chain may stop before the end only for prefix and search. Compare
  // every capture with the ordered threads, including absent optional
  // fields, empty spans and ambiguous exits that need the fallback.
  for (auto pattern :
       {R"(^(?<key>[a-z]+):(?<value>[0-9]*))", R"(^([a-z]+):([0-9]+)$)",
        R"(^((a*)b+)(c*))", R"(^([a-z]+)(?::([0-9]+))?$)",
        R"(^([a-z]+):([0-9]{2})\b)", R"(^([a-z]+)(bc))", R"(^([a-z]+?)(b+))",
        R"(^([^:]+):([^\x00]*))"}) {
    check(pattern, std::array{""sv, "a"sv, "a:"sv, "a:0"sv, "a:42"sv, "a:42."sv,
                              "a:42b"sv, "a:42\n"sv, "a::"sv, "abc"sv,
                              "aabbccc!"sv, "a:4\0b"sv, "a:42:7"sv});
  }
  for (auto pattern : {R"(^([a-z]+):([0-9]+)$)", R"(^([a-z]+):([0-9]*))"}) {
    Compiled portable(pattern, false);
    assert(portable.chain && !portable.chain->native);
    assert(portable.program.rows.empty() && portable.program.edges.empty());
    assert(!portable.one_pass && !portable.large);
  }
  // Exiting a negated class proves the delimiter only when there is
  // another byte. Saves can separate the run and the delimiter. The
  // mandatory suffix still has to fit and match, including after EOF.
  {
    std::vector<std::string> records;
    for (int width : {0, 1, 2, 15, 16, 17, 31, 32, 33, 63, 64, 254, 255, 256}) {
      std::string field(width, 'x');
      auto row = field + ";-ID;A;;Z;;;;!"s;
      records.push_back(row);
      records.push_back(field);
      records.push_back(field + ";");
      records.push_back(field + ";-I");
      records.push_back(field + ";-IX;A;;Z;;;;!");
      records.push_back(row + "x");
      records.push_back(field + "\0!"s);
      auto numbers = std::string(width, '8');
      records.push_back(numbers + ";" + field + ";");
      records.push_back(numbers + ";;" + numbers + "!");
      records.push_back(numbers + ";" + field + ";-1!");
      records.push_back(numbers + ";@;" + numbers + "!");
    }
    check(
        R"(^(?<first>([^;]*));-ID;([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*);([^;]*)$)",
        records);
    check(R"(^(([^\x00]*))\x00!$)", records);
    check(R"(^([^;]*)(;)?-ID;([^;]*)$)", records);
    check(R"(^([0-9]*);([a-zA-Z_]*);([0-9/-]*)!$)", records);
    check(R"(^([0-9]*?);([a-zA-Z_]*?);([0-9/-]*?)!$)", records);
  }

  // A fixed prefix may end exactly at the first capture cut. Nested
  // captures and optional fields must keep their own offsets.
  for (int width : {15, 16, 17, 23, 31, 32, 33}) {
    auto pattern = "^(([A-Z]{" + std::to_string(width) +
                   R"(})-[0-9]{2}):([a-z]+)(?:/([^\x00]+))?$)";
    auto good = std::string(width, 'Q') + "-04:field";
    std::vector<std::string> subjects = {good, good + "/value", good + "/",
                                         good.substr(1), good + "/a\0b"s};
    for (int i = 0; i < width; ++i) {
      auto bad = good;
      bad[i] = i % 2 ? '@' : '[';
      subjects.push_back(bad);
    }
    check(pattern, subjects);
  }
  for (auto pattern : {R"(^([0-9]{4}-[A-Z]{8}:[\x80-\xff]{5})([a-z]+))",
                       R"(^([0-9]{4}-[A-Z]{8}:[\x80-\xff]{5})([a-z]+)$)"}) {
    auto token = "0102-ABCDEFGH:" + std::string(5, '\xff') + "abc";
    check(pattern, std::array{token, token + "?", token.substr(1),
                              token.substr(0, 15) + " " + token.substr(16)});
  }
  // x86 length guards switch from sign-extended imm8 to imm32 at 128.
  for (auto width : {126, 127, 128, 129}) {
    auto pattern = "^([a-z]{" + std::to_string(width) + "})([0-9]+)$";
    auto field = std::string(width, 'a');
    check(pattern, std::array{field.substr(1), field, field + "3", field + "a3",
                              field + "31!"});
  }
  // Unequal literal arms can skip lowering. Search keeps source order
  // while a full match must still consider a longer second alternative.
  for (auto pattern : {"ab|abcd", "abcd|ab", "(?:ab)|abcd", "a|abcd", "abc|def",
                       "abc|de+", "ab|", "ab|ab[c]d"}) {
    check(pattern, std::vector<std::string>{"", "a", "ab", "abc", "abcd",
                                            "abcde", "xabcdyab", "defabc"});
  }
  // A large alternation uses the frontier as a restart filter. Check
  // word boundaries, EOF and repeated hits after the row cache grows.
  {
    auto text = std::string(4096, '!');
    check(R"(\b(abc|a[0-9]+)\b|x{4096})",
          std::vector<std::string>{text, text + "abc", text + "abc a12 abcx",
                                   text + "a9!abc!", text + "zabc"});
  }
  // Overlapping vector loads must count each candidate once. Two distinct
  // starts, even in different packets, must still use ordered iteration.
  for (auto [pattern, hit] : {std::pair{"y"sv, "y"sv},
                              {"abc"sv, "abc"sv},
                              {"(?i)abc"sv, "aBC"sv},
                              {"aaa"sv, "aaa"sv},
                              {"[ac]"sv, "a"sv}}) {
    std::vector<std::string> inputs;
    for (size_t n : {15, 16, 17, 18, 19, 30, 31, 32, 33, 34, 35, 63, 64, 65, 66,
                     67, 95, 96, 97}) {
      std::string miss(n, 'x');
      inputs.push_back(miss);
      for (size_t i = 0; i + hit.size() <= n; ++i) {
        auto text = miss;
        text.replace(i, hit.size(), hit);
        inputs.push_back(text);
        text.replace(n - hit.size(), hit.size(), hit);
        inputs.push_back(text);
      }
    }
    check(pattern, inputs);
  }
  // The first span search can initialize a deferred scanner. A capture
  // must refer to the last repetition, even on subsequent searches.
  for (int n : {2, 8, 13, 17}) {
    std::string fields;
    for (int i = 0; i < n; ++i) fields += std::to_string(i) + ",";
    check("(.*?,){" + std::to_string(n) + "}z",
          std::vector<std::string>{fields, fields + "z", fields + ",z",
                                   "x\n" + fields + "z" + fields + "z"});
  }
  // An anchored fixed-width match has a single possible start. Reject
  // out-of-range bytes in every position, including overlapping packets.
  for (int width = 15; width <= 33; ++width) {
    std::string pattern, hit;
    for (int i = 0; i < width; ++i) {
      pattern += i % 2 ? R"([\x80-\xfe])" : "[a-c]";
      hit += i % 2 ? '\xfe' : 'a';
    }
    std::vector<std::string> inputs{hit, hit.substr(1), "!" + hit, hit + "!"};
    for (int i = 0; i < width; ++i) {
      auto bad = hit;
      bad[i] = i % 2 ? '\x7f' : 'd';
      inputs.push_back(bad);
      bad[i] = i % 2 ? '\xff' : 'Z';
      inputs.push_back(bad);
    }
    check("^" + pattern, inputs);
    check(pattern + "$", inputs);
    check("^" + pattern + "$", inputs);
  }
  // A verbatim direct plan must preserve high bytes, embedded NULs and
  // the last-byte filter of a repeated prefix at the direct width limit.
  for (size_t n : {1, 2, 3, 4, 31, 32, 63, 64, 65}) {
    auto key = std::string(n - 1, 'a') + '\xff';
    for (char last : {'\0', 'x', '\xff'}) {
      key.back() = last;
      check(key, std::vector<std::string>{"", key, key + key,
                                          std::string(145, 'a') + key});
    }
  }
  // Only a single atom can be a direct unbounded run. Include escapes
  // and terminals that are literals, plus multi-atom repetitions.
  {
    std::vector<std::string> inputs{"",         "aaa",        "abc+",
                                    "abc*",     "foo",        "fooaa",
                                    "aaa!abc*", "aab\nabc++", "foo]"};
    for (View pattern : {"a+", "[a-c]*", R"(\x61+)", R"(\w*)", R"(abc\+)",
                         R"(abc\*)", "[a-z]*foo.*", "a(?:bc)+", "foo[a-z]+"})
      check(pattern, inputs);
  }
  // An earlier short alternative wins even when a longer one fits.
  // Check both priorities, truncated input and the last legal lane.
  {
    std::vector<std::string> inputs;
    for (size_t n : {0, 1, 7, 8, 31, 32, 63, 88, 89, 95, 96}) {
      auto pad = std::string(n, '!');
      for (auto tail : {"a", "abcdefg", "abcdefgh", "abcdefgha", "zabb"})
        inputs.push_back(pad + tail);
    }
    check("a|abcdefgh", inputs);
    check("abcdefgh|a", inputs);
    check(".abb|b", inputs);
  }
  // Count complete segments and an unterminated suffix independently.
  // The exit may overlap the fallback, and a nonmember may match neither.
  {
    std::vector<std::string> inputs;
    for (unsigned i = 0; i < 4096; ++i) {
      std::string s;
      for (int j = 0; j < 6; ++j) s += "ab!?"[(i >> (2 * j)) & 3];
      inputs.push_back(s);
    }
    for (size_t n : {31, 32, 33, 63, 64, 65, 255, 256, 257}) {
      auto pad = std::string(n, 'a');
      inputs.push_back(pad + "!!" + pad + "b" + pad);
      inputs.push_back(pad + "!" + std::string(n, '?'));
      inputs.push_back(std::string(n, '!'));
      inputs.push_back(pad + "\xff" + pad + "b" + pad);
    }
    check("[^!]*[b!]|a", inputs);
    check("[^!]*[a!]|[a!]", inputs);
    check("[^!]*b|a", inputs);
    check(R"([^\xff]*[\xffb]|[a?])", inputs);
  }
  // Check both ends of the last (potentially overlapping) SIMD packet.
  Bits letters, single;
  letters.range('b', 'z');
  single.set('a');
  for (size_t length = 0; length <= 81; ++length) {
    for (size_t pos : {size_t{0}, length / 3, length}) {
      for (size_t hit = 0; hit <= length; ++hit) {
        std::string text(length, 'a');
        if (hit < length) text[hit] = 'z';
        assert(next_in(text, pos, Interval(letters)) == text.find('z', pos));
        assert(next_in<true>(text, pos, Interval(single)) ==
               text.find('z', pos));
      }
    }
  }
  for (int bit = 0; bit < 256; ++bit) {
    Bits set;
    set.set(bit);
    unsigned char table[256];
    set.expand(table);
    for (int i = 0; i < 256; ++i) assert(table[i] == set.has(i));
  }
  {
    Bits sets[8];
    for (int i = 0; i < 256; ++i)
      for (int k = 0; k < 8; ++k)
        if (i & (1 << k)) sets[k].set(i);
    unsigned char table[256];
    Bits::expand_flags(table, sets[4], sets[7]);
    for (int i = 0; i < 256; ++i)
      assert(table[i] == ((i >> 4 & 1) | (i >> 6 & 2)));
    Bits::expand_flags(table, sets[0], sets[1], sets[2], sets[3], sets[4],
                       sets[5], sets[6], sets[7]);
    for (int i = 0; i < 256; ++i) assert(table[i] == i);
  }

  // A token may cross a packet boundary, end exactly on it, or fill
  // multiple packets. Verify the winning group as well as the span.
  {
    std::vector<std::string> inputs;
    for (size_t i = 0; i <= 130; ++i) {
      auto gap = std::string(i, ' ');
      inputs.push_back("if" + gap + " if else _x A1 if if " +
                       std::string(96, 'x') + " if_if else\xffif _x A1 else if");
      inputs.push_back("else " + gap + "if");
      inputs.push_back("ABC" + gap + "AbcabcabcABc" + gap + "abc");
      inputs.push_back(gap + "asXingashing asYing bshing" + gap);
    }
    check(R"(\b(if)\b|\b(else)\b|\b(_x)\b|\b(A1)\b)", inputs);
    check(R"((?i)abc)", inputs);
    check(R"(\w+)", inputs);
    check(R"([a-zA-Z0-9]+)", inputs);
    check(R"([a-z]shing)", inputs);
    check(R"((a+)*[b-z])", inputs);
  }
  // A changed filter must retain the next possible start, even if it
  // overlaps a rejected pair or falls in the final partial packet.
  {
    std::vector<std::string> inputs;
    for (size_t n = 0; n <= 128; ++n) {
      auto gap = std::string(n, 'x');
      inputs.push_back("aaxxxeaxxxe" + gap + "aabcde");
      inputs.push_back(gap + "aaxxxeaxxxeaabcde" + gap);
      inputs.push_back(gap + "aaxxxeaxxxeaxxxe" + gap);
      inputs.push_back("aaxxxe" + gap + "axxxeaabcde" + gap);
    }
    check("[a-z]abcde", inputs);
    check("([a-z])(abcde)", inputs);
  }
  // Reverse delimiter probes may only tighten the lower bound inside
  // the current lazy run. Exercise both sides of each packet seam.
  {
    std::vector<std::string> inputs;
    for (size_t n = 0; n <= 96; ++n) {
      auto body = std::string(n, 'a');
      inputs.push_back("}] head {item} next {" + body + "}");
      inputs.push_back("}] head {item} next {" + body + "}!");
      inputs.push_back("}] " + body + " {a} {b}");
      inputs.push_back("}] " + body + "\n {a}");
    }
    check(R"(^([^ ]+) (.*?) \{([^}]*)\}$)", inputs);
  }
  // A leading save can hide a choice until analysis advances the entry.
  // Check named groups and count/iteration on both sides of the short path.
  for (auto pattern :
       {R"((?<item>(?:ab|ac|bc)(?<id>[0-9]{2})))",
        R"((?<item>ab|ac)|(?<other>bc))", R"(^(?<head>\S{2})(?<tail>\S)\b)"}) {
    std::vector<std::string> inputs{"",     "ab",   "ac12",
                                    "abc!", "abc1", "bc23ab01"};
    for (auto n : {255, 256, 257, 511, 512, 513})
      inputs.push_back(std::string(n - 8, '!') + "bc12ac34");
    check(pattern, inputs);
  }
  // A separator proves existence only. Preserve capture order and greed
  // when a candidate lacks its optional trailer or starts inside a run.
  {
    std::vector<std::string> lines{
        "",
        "a://",
        "ab://xy",
        "aa9://x/yz ",
        "9://t a://b/ c://d",
        "aa:abbb",
        "a:b a:c!",
        "a:bc:a:b!",
        "aa:a",
        "aa::bbba",
        std::string(1024, 'a') + "://b/" + std::string(256, 'c')};
    constexpr View address = R"(([a-z][a-z0-9]*)://([^ /]+)(/[^ ]*)?)";
    Compiled plan(address, false);
    assert(plan.routes.probe == EntryPlan::Probe::separator);
    assert(plan.engine.get<OrderedScan>());
    check(address, lines);
    check(R"((a+):([bc]+)(!)?)", lines);
    check(R"((a*)a:([a-z])(?:b|c)?)", lines);
    check(R"((a+):([a-z]+?)(b*))", lines);
    check(R"((a+):([a-z]+)\?)", lines);
  }
  // The final loaded block may overlap an earlier one. Include unique,
  // duplicate, invalid and high-bit hits around every vector boundary.
  {
    std::vector<std::string> lines;
    const std::string word = "0123456789abcdef";
    for (size_t n = 31; n <= 97; ++n) {
      auto pad = std::string(n - 2, '_');
      lines.push_back(pad + "ay");
      lines.push_back(pad + "\ny");
      lines.push_back("y" + pad + "y");
      lines.push_back("ay" + pad + "ay");
      lines.push_back(pad + "\xff\x80");
      lines.push_back(std::string(n - word.size(), '_') + word);
      lines.push_back(word + std::string(n - word.size(), '_'));
      lines.push_back(word + std::string(n - word.size(), '_') + word);
      lines.push_back("a" + std::string(n, 'm') + "x");
    }
    check(R"(.y)", lines);
    check(R"([abcy\x80])", lines);
    check(word, lines);
    for (auto n : {62, 63, 80, 125})
      check("[a-q][^u-z]{" + std::to_string(n) + "}x", lines);
  }
  // Compare mandatory delimiter pairs across every packet alignment.
  // Include overlapping false pairs and an unbounded path between markers.
  {
    std::vector<std::string> lines;
    for (size_t i = 0; i < 64; ++i) {
      auto pad = std::string(i, '!');
      lines.push_back(pad + "1/23/45 01/2/34 8/9/00");
      lines.push_back(pad + "11/2/3/44/55" + std::string(270, '/') + "7/8/90");
      lines.push_back(pad + "2.25.190.01...22.04.050.11");
      lines.push_back(pad + "a/1234567/b a/12/b a/1/b a//b");
      lines.push_back(pad + "a/" + std::string(150, 'x') + "/b");
      lines.push_back(pad + "xxyy\nyyy");
    }
    check(R"(([0-9]{1,2})/([0-9]{1,2})/[0-9]{2})", lines);
    check(R"((?:[0-9]{1,3}\.){3}[0-9]{1,3})", lines);
    check(R"(a/(?:[0-9]{1,2}|[0-9]{7})/b)", lines);
    check(R"(a/(?:x*|[0-9]{1,2})/b)", lines);
    check(R"(.y)", lines);
    check(R"(.*[^A-Z]|[A-Z])", lines);
    check(R"([xy]*y|x)", lines);
    check(R"([/]{33,}?7)", lines);
  }
  {
    std::vector<std::string> lines;
    for (size_t n = 0; n < 128; ++n) {
      const auto pad = std::string(n, ' ');
      for (size_t k : {0, 1, 6, 7})
        lines.push_back(pad + "x/" + std::string(k, 'a') + "/y" +
                        std::string(200, '!'));
      lines.push_back("M!\n" + pad + "MMARKER tail");
      lines.push_back(pad + std::string(64, 'A') + "MARKER ok\n" +
                      std::string(n, 'z') + "MARKER");
    }
    check("x/[a-z]{0,7}/y", lines);
    check("[ -~]*MARKER.*", lines);
  }
  for (int n : {15, 16, 17, 24, 25, 31, 32, 33, 64, 65}) {
    std::vector<std::string> lines;
    for (int i = 0; i < 32; ++i)
      for (int delta : {-1, 0, 1})
        lines.push_back(std::string(i, '!') + std::string(n + delta, '_') + " " +
                        std::string(31 - i, 'x'));
    check(R"(\b\w{)" + std::to_string(n) + R"(,}\b)", lines);
  }
  {
    std::string word = "東京駅・北口·改札";
    check(word, std::vector<std::string>{
                    word, std::string(500, 'x') + word, word + word,
                    std::string(130, char(0xc2)) + word,
                    word.substr(0, 16) + std::string(200, '.') + word});
  }
  // Compare both optimized counts and actual match addresses against
  // Thompson execution. Put exits on both sides of vector boundaries.
  {
    std::vector<std::string> inputs{
        "",         "A!",          "\n=\n",    "AAAA=AAAA\n==",
        "x\tx END", "x END y END", "xy ABCDxY"};
    for (int n : {15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 255}) {
      std::string pad(n, 'A');
      inputs.push_back(pad + "!\n" + pad + "=" + pad);
      inputs.push_back("!" + pad + "\n!" + pad + "!");
      inputs.push_back(pad + "\n" + pad + "\n");
      inputs.push_back(pad + "abCDefgh FooBar WXYZ1234");
      inputs.push_back(pad + " a END" + pad + " b END");
    }
    std::string dense;
    for (int i = 0; i < 400; ++i) dense += "a=\n";
    inputs.push_back(dense);
    for (auto pat :
         {".*[^A-Z]|[A-Z]", "[^!]*[A-Z]|!", ".*.*=.*", "[^!]*A[^!]*",
          R"(\w+\s+END)", R"(\w+\s+END\s+\w+)", "(?i)abcdef|foobar|wxyz1234",
          "(?i)abcd|abcdef|abcdxy", "(?i)abcdef|foobar|xy", "AAA", "A!A"})
      check(pat, inputs);
    for (int n : {15, 16, 30, 31, 32, 33, 63}) {
      std::string run(n, 'b'), needle = run + 'a';
      std::string near = run.substr(1) + 'a';
      check(needle,
            std::vector<std::string>{
                near, near + needle, needle + needle,
                "a" + run + near + "a" + needle, std::string(100, 'a') + needle,
                run + run + needle, needle + near + needle});
    }
    check(R"(^(a+);(b+);(c+);(d+);(e+);(f+);(g+);(h+);(?<last>i*)$)",
          std::vector<std::string>{"", "a;b;c;d;e;f;g;h;", "a;b;c;d;e;f;g;h;i!",
                                   "a;b;c;d;e;f;g;h;" + std::string(300, 'i')});
  }

  // Long runs may start and end in different mask packets. Include
  // unaligned restarts, entirely full packets and a partial final packet.
  for (int width : {33, 63, 64, 65, 96}) {
    std::vector<std::string> inputs;
    for (int offset : {0, 1, 15, 31, 32, 33}) {
      auto prefix = std::string(offset, '!');
      for (int delta : {-1, 0, 1}) {
        auto run = std::string(width + delta, 'A');
        inputs.push_back(prefix + run + "!" + run + run + "!" + run);
      }
    }
    check("(?:[A-C]+){" + std::to_string(width) + "}", inputs);
  }
  check("[a-z]+aaa",
        std::vector<std::string>{"aaa", "aaaa", "aaaaaaa", "baaa!aaaaa!aaa",
                                 std::string(130, 'a') + "!baaa"});
  // The fallback is empty even at EOF. A near miss must not hide a
  // later run, revisit each suffix, or turn a prefix into a full match.
  std::vector<std::string> runs{"", "A", "AAAAB", "ABAAAAA", "AAAABAAAAB"};
  for (int n :
       {15, 16, 31, 32, 33, 63, 64, 65, 99, 100, 101, 198, 199, 200, 201}) {
    auto a = std::string(n, 'A');
    runs.push_back(a);
    runs.push_back(a + "!" + a + "A");
    runs.push_back(std::string(n, '\xff') + "a");
  }
  for (auto pat :
       {"(?:A+){5}", "(?:A{2,}){2,4}", "(?:A+){5}|", "A+A+|", "(?:A{3})?",
        "[A-Z]{5}|", R"((?:[A\xff]+){4}|)", "(?:A+?){3}|", "(A+){3}|", "A+BA+|",
        "A{3,7}|", "A{3}|B", "A{3}|()", "A*|"})
    check(pat, runs);
  static_agrees<"(?:A+){5}|">(runs);
  static_agrees<"(?:A+){5}">(runs);
  static_agrees<"A{3}|">(runs);
  static_agrees<"A{3,7}|">(runs);
  static_agrees<"(?:A+?){3}|">(runs);
  constexpr auto wide = rexc::bytes::regex<"(?:A+){200}|">;
  auto re = rexc::bytes::compile("(?:A+){200}|");
  assert(re);
  for (auto n : {198, 199, 200, 201, 10000}) {
    std::string text(n, 'A');
    auto expected = n < 200 ? size_t(n) + 1 : size_t(2);
    auto verify = [&](const auto& regex) {
      assert(regex.test(text) == (n >= 200));
      assert(bool(regex.match(text)) == (n >= 200));
      assert(regex.prefix(text).view().size() == (n >= 200 ? text.size() : 0));
      assert(regex.find_all(text).count() == expected);
      size_t seen = 0;
      for (const auto& m : regex.find_all(text)) {
        size_t pos = n < 200 ? seen : seen * n;
        assert(m.view().data() == text.data() + pos);
        ++seen;
      }
      assert(seen == expected);
      assert(regex.find_all(text + "!" + text).count() == expected * 2);
    };
    verify(wide);
    verify(*re);
  }
  for (const auto& c : edges::byte_cases(12))
    check(c.pattern, std::array<View, 1>{c.text});

  for (const auto& c : edges::alternate_byte_cases(32))
    check(c.pattern, std::array<View, 1>{c.text});

  // A disallowed suffix byte may still start the next match. A legal
  // interior byte cannot rule out any overlapping candidate.
  for (int n : {1, 31, 32, 33, 63, 64, 65, 80, 95, 125}) {
    auto width = "{" + std::to_string(n) + "}";
    auto body = std::string(n, 'a');
    auto hit = "a" + body + "x";
    std::vector<std::string> subjects{"x" + body + "x",
                                      std::string(190, 'x'),
                                      "x" + hit + hit,
                                      "a" + std::string(n, 'x') + "x",
                                      "a" + body + "\xff",
                                      std::string(191, '\x80') + hit,
                                      std::string(111, '\xff') + hit};
    for (int i : {0, n / 2, n - 1}) {
      auto broken = hit;
      broken[i + 1] = 'z';
      subjects.push_back(broken + hit);
      subjects.push_back(broken + std::string(90, 'x'));
    }
    // Interrupt a sequence of rejected tails in every probe lane.
    for (int count = 1; count <= 9; ++count) {
      std::string near, bad;
      for (int j = 0; j < count; ++j) {
        near += body + "x";
        bad += body + "ux";
      }
      subjects.push_back(near + hit);
      subjects.push_back(bad + hit);
    }
    for (auto prefix : {"[a-q][^u-z]", "[ax][a-c]", "[a-q][a-x]"}) {
      check(prefix + width + "x", subjects);
      check(prefix + width + R"([x\xe0-\xff])", subjects);
    }
  }

  // A skip may return an extra candidate but must never cross the
  // earliest tail with a sufficiently large gap to its predecessor.
  {
    std::mt19937 rng(1979);
    for (size_t step = 2; step <= 128; ++step) {
      for (unsigned density : {2u, 10u, 30u, 50u, 80u, 98u}) {
        std::string text(1024, 'a');
        for (auto& c : text)
          if (rng() % 100 < density) c = 'x';
        text += std::string(step - 1, 'a') + "x";
        for (size_t i = step - 1; i < text.size(); i += 17) {
          auto expected = text.find('x', i);
          while (expected != View::npos &&
                 View(text).substr(expected + 1 - step, step - 1).find('x') !=
                     View::npos)
            expected = text.find('x', expected + 1);
          for (auto at : {next_tail(text, i, 'x', step),
                          next_tail<false>(text, i, 'x', step)}) {
            assert(at >= i && at <= expected);
            assert(at == View::npos || text[at] == 'x');
          }
        }
      }
    }
  }

  // Sparse prefixes should not pay for an extra whole-subject scan.
  // Check both a class after the prefix and alternatives with distinct tags.
  constexpr View paths[] = {
      R"(cache[/:]store[/:]src[/:][^/:]+[/:]([a-z0-9_-]+)-([0-9]+\.[0-9]+)[/:])",
      R"(cache/store/src/[^/]+/([a-z0-9_-]+)-([0-9]+\.[0-9]+)/)"
      R"(|cache:store:src:[^:]+:([a-z0-9_-]+)-([0-9]+\.[0-9]+):)"};
  for (View pattern : paths) {
    Compiled plan(pattern, false);
    assert(plan.routes.probe == EntryPlan::Probe::ordered &&
           plan.prefilter.prefix);
    assert(!plan.routes.use_witness());
    assert(!plan.prefilter.prefix->lookahead);
    auto miss = "cache/store/src/a/lib-x/ "s + std::string(4096, 'c');
    auto hit = "cache/store/src/a/lib-1.2/"s;
    check(pattern,
          std::array{miss, miss + hit, hit + miss + "cache:store:src:b:mod-2.0:",
                     "cache/store:src/a/lib-1.2/" + miss});
  }

  // Exercise the first and second continuation columns separately. The
  // prefix scan must skip the decoys even when resuming after a real hit.
  {
    constexpr View pattern = R"(Topic-(Open|Close|Pause))";
    Compiled plan(pattern, false);
    assert(plan.routes.probe == EntryPlan::Probe::ordered &&
           plan.prefilter.prefix);
    assert(!plan.routes.use_witness());
    auto& prefix = *plan.prefilter.prefix;
    assert(prefix.lookahead == 2);
    std::string gap;
    for (int i = 0; i < 64; ++i) gap += "Topic-None Topic-Other ";
    std::vector<std::string> inputs{gap, "Topic-", "Topic-O"};
    for (auto n : {0, 1, 15, 16, 31, 32, 33, 63, 64, 255, 256, 257}) {
      std::string lead(n, '!');
      auto miss = lead + gap;
      auto hit = miss + "Topic-Open";
      assert(prefix.next(miss, n) == View::npos);
      assert(prefix.next(hit, n) == miss.size());
      inputs.push_back("Topic-Close" + hit + gap + "Topic-Pause");
    }
    check(pattern, inputs);
  }

  // An accepting branch removes later constraints. Keep overlapping
  // prefixes, zero trips, lazy loops and high bytes at the SIMD tail.
  for (View pattern :
       {R"(aaa(bc|de))", R"(aaa(b|de))", R"(aaa(bc|))", R"(aaa\s*?(bc|de))",
        R"(aaa(\x00x|\xffy))", R"(aaa(bc)|aaa(de|f))"}) {
    std::vector<std::string> inputs;
    for (int n = 0; n < 68; ++n) {
      auto gap = "aaazaaabx"s + std::string(n, 'a');
      inputs.push_back(gap + "aaa");
      inputs.push_back(gap + "aaab");
      inputs.push_back(gap + "aaadeaaa  bcaaaf");
      inputs.push_back(gap + "aaa\0xaaa\xffy"s);
    }
    check(pattern, inputs);
  }

  // A wide predicate with one possible ASCII byte in a column should
  // keep that filter even when a native full-match verifier is available.
  for (size_t n : {63, 80, 125, 126}) {
    auto pattern = "[A-Z][^!]{" + std::to_string(n) + R"(}[!\xC0-\xEF])";
    Compiled plan(pattern, true);
    assert(plan.routes.probe == EntryPlan::Probe::sparse_column);
    auto field = "X"s + std::string(n, 'a');
    auto gap = std::string(4097, 'x');
    check(pattern,
          std::array{field, field + "!", gap + field + "\xc1",
                     gap + field + "\xff", field + "!" + gap + field + "!"});
  }

#ifdef REXC_DETAIL_AVX2
  // Pair lookahead can cross the last aligned block. A later hit in a
  // lower lane must not win when the eight masks are combined.
  alignas(32) char storage[608];
  for (size_t offset = 0; offset < 32; ++offset) {
    auto p = storage + offset;
    for (size_t pos : {0, 31, 32, 127, 255, 256, 511, 543}) {
      std::fill_n(p, 576, '.');
      for (size_t j = 2; j < pos; j += 32) p[j] = 'Z';
      p[pos] = p[560] = 'Z';
      p[pos + 1] = p[pos + 2] = p[561] = p[562] = 'Q';
      auto verify = [&](auto scan, size_t gap) {
        assert(scan({p, pos + gap}, 'Z', 'Q') == View::npos);
        assert(scan({p, pos + gap + 1}, 'Z', 'Q') == pos);
        assert(scan({p, 576}, 'Z', 'Q') == pos);
      };
      verify(Filter::sparse_pair<1>, 1);
      verify(Filter::sparse_pair<2>, 2);
    }
  }
#endif
  {
    std::string text(8192, '.');
    for (size_t i = 1024; i < text.size(); i += 64) text[i] = 'Z';
    check("ZQZQZQZQZQ", std::array{text, text + "ZQZQZQZQZQ"});
  }

  // A dense header can precede pages of sparse text. Search and
  // iteration must still agree on the second and subsequent matches.
  for (size_t size : {4095, 4096, 4097, 8192}) {
    auto header = "entry entry entry "s + std::string(size - 24, 'x');
    check("entry", std::array{header + " entry", header + " other"});
    auto line = "lib/alpha/box-17/ get_key "s + header;
    auto text = std::array{line + " lib/beta/out-19/ set_key",
                           line + " lib/beta/out-x/ set_"};
    check(R"(lib/[^/]+/([a-z]+)-(\d+)/)", text);
    check(R"(get_(\w+)|set_(\w+))", text);
    check(R"(([a-z]et|[a-z]ntry)[_ ])", text);
  }

  // Rewind only over the prefix before the separator. When searching
  // from a nonzero offset the original left context still matters.
  std::vector<std::string> source{
      "",
      "x",
      "ab::",
      "1foo::bar::baz",
      "::1abc::0::",
      "123::a::b",
      "cab/ABC/DE",
      "ab/A/b{/HI",
      "x[1] y[2] z[]",
      "_a[ \n]abc[][]",
      "aa[1234567890123456789012345]bb[x]",
      "x[1]y[2] z[3]a[]",
      "aa END!  bb END",
      "a_t A_t foo_t 123a_t [a_t]",
      "\n\t \t",
      "x \t\n",
      "if(foo) xif for\t return\t",
      "class A {}; struct if{}; using x = Foo;",
      "xint64_t,uint8_t uint32_tx size_t; std::size_t",
      " \"\\\"\" \n \"",
      "\"a\\\"b\\\"c\"d",
      "\"\\\n\"ok\"",
      "E#EaE#EBE",
      "E#xEfooE",
      "// none // TODO",
      "// //\n// XXX",
      "// T\n//FIXME",
      "constexpr f()",
      "  if(foo) return x;",
      "\t if (x)  return 0; // end",
      " \n if() return z;",
      "x\n if() return early;",
      "aaaabb",
      "aaa",
      "aabB"};
  check(R"(^\s*if\s*\((.*)\)\s+return\s+([^;]+);)", source);
  check(R"((?m)^\s*if\s*\((.*)\)\s+return\s+([^;]+);)", source);
  check(R"(^a*(a+)(b*))", source);
  check(R"(^a*b(.*))", source);
  for (auto n : {16, 31, 32, 33, 64, 255, 256, 257, 512}) {
    source.push_back(std::string(n, ' ') + "if   while\tstruct Foo Foo::A::B");
    source.push_back(std::string(n, 'a') + "uint8_t x[7] sizeof(size_t)");
  }
  for (View pattern :
       {R"([A-Za-z_]\w*(?:::\w+)+)", R"([abc][a-d]*(?:/[A-Z]+)+)",
        R"(\b(\w+)\[([^\]\n]{1,24})\])", R"(\b\w+\s+END)", R"(\b[A-Z]\w*_t\b)",
        R"([ \t]+$)", R"( {4,})", R"(//.*(?:TODO|FIXME|XXX|HACK))",
        R"(\b(?:consteval|constexpr)\b.*\()",
        R"(\b(?:u?int(?:8|16|32|64)_t|size_t)\b)",
        R"(([ \t]*)\b(?:if|for|while|switch|return)\b([ \t]*))",
        R"(\b(class|struct|enum|using)\s+([a-zA-Z_]\w*))",
        R"("(?:[^"\\\n]|\\.)*")", R"(E(?:#[AE]|[^E#])*E)"})
    check(pattern, source);
  static_agrees<R"(\b(\w+)\[([^\]\n]{1,24})\])">(source);
  for (int n = 2; n <= 33; ++n)
    check("[a ]{" + std::to_string(n) + ",}", source);

  std::mt19937 random(5807);
  std::vector<std::string> inputs{"", "A", "X", "X1", "x\nX2", "\0\0X\xff"s};
  for (size_t n : {7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 128, 255, 256, 257,
                   511, 512, 1025}) {
    std::string text(n, '#');
    for (auto& c : text) c = "abc#X012!_\n\xff\0"[random() % 13];
    inputs.push_back(text);
    for (auto sample : {"X", "aX123", "bcX!", "abcXfoo", "Xb", "aXb", "XXb",
                        "aabXb", "a#abcd", "a123X1234567"})
      inputs.push_back(std::string(n, ' ') + sample);
  }
  // Epsilon paths, joins, nullable loops and optional suffixes exercise
  // both sides of the mandatory byte. A zero-length exit can never imply
  // an adjacent predicate.
  for (View pattern : {R"((a?)*X(?:1|2))",
                       R"((?:ab|)X(?:a|bc|))",
                       R"((?:a+?|bb)*?X(?:b*)*)",
                       R"((a|ab|bc)+X(b|!))",
                       R"((?:a{1,4}|bb?)X!?)",
                       R"((?:a|b)X(?:a||b))",
                       R"((?:abc|X)+X(?:foo|bar|baz))",
                       R"((?:a|bX)X(?:X|b))",
                       R"((?:aX|bX|cX)\d{0,4})",
                       R"(\b[a-z0-9]{1,8}X\d{4,8}\b)",
                       R"((?m)^\w*X.*$)",
                       R"([\x00\xff]*X(?:\xff|\x00))",
                       R"((a|(?:b?)*?)X(?:y|z)?)",
                       R"((?:X|abc){1,4}X(?:|b))",
                       R"((?:a*)?X(?:(?:[abc]*?)*)b)",
                       R"(a#[a-z]{3,5})",
                       R"(\b\d{2,4}\b)",
                       R"([abc][a-z0-9_]*)",
                       R"(\d+)",
                       R"([abc]+)",
                       R"([^\n]+)",
                       R"(\w+(?:Xb|bc|ab)\b)"})
    check(pattern, inputs);

  // A carry from the last lane of a block may extend the previous
  // match, start a fresh one, or expire on a delimiter.
  for (View pattern :
       {R"([ab][bc]*)", R"([ab][abc]*)", R"([ab][ac]*)", R"(a[bc]*)",
        R"([a-c]a*)", R"(a*)", R"([a-c]+)", R"([\x00\xff]+)", R"(\w+)",
        R"(\w{2,})", R"(\b\w{3,5}\b)", R"(\b\d+\b)", R"(\b[ac]{1,4}?\b)",
        R"(\b[A-Z0-9]{2}\b)", R"(\b[0-9_]{2,}\b)", R"(\b[^a]{2,8}\b)",
        R"(\b[0-9]{0,6}\b)"})
    check(pattern, inputs);

  // Distinct initial and interior keys must be paired by branch. Keep
  // shorter matches, overlapping starts, and embedded NULs in the corpus.
  std::vector<std::string> choices;
  for (unsigned i = 0; i < 66; ++i)
    for (const auto& token :
         {"alpha/x/"s, "alpha/x/long/"s, "alpha/"s, "bravo/y/"s, "bravo/y/42"s,
          "alpha/x/a"s, "alpha/\0x/"s, "charlie/"s, "aaaaaab/"s}) {
      choices.push_back(std::string(i, 'a') + token);
      choices.push_back(std::string(255 + i, '/') + token + "bravo/y/42");
    }
  for (View pattern : {R"(alpha/x/|bravo/y/)", R"(alpha/x/long/|alpha/)",
                       R"(alpha/x/\w+|bravo/y/\d+)", R"(alpha/|alpha/x/long/)",
                       R"(alpha/[ab]/|bravo/\d+/)", R"(alpha|\d+)",
                       R"(aaaaab/|aaaaaab/)", R"(alpha/\x00x/|charlie/)"})
    check(pattern, choices);

  std::vector<std::string> overlap;
  for (char c : {'a', 'x', 'u', 'z'}) {
    auto miss = "foobar" + std::string(4096, c);
    overlap.push_back(miss);
    overlap.push_back(miss + "qux");
    overlap.push_back(miss + "bazxxxqux");
    overlap.push_back(miss + "\nfoobaz");
  }
  check(R"((foo|foobar)(.*)(baz|qux))", overlap);

  // A prefix that would accept at EOF can be a false positive before
  // another word byte. Early acceptance must preserve that right context.
  std::vector<std::string> beginnings;
  for (size_t i = 0; i <= 9; ++i)
    for (auto sample : {"int", "int8", "char", "charcoal", "CLASS", "CLASSic"})
      beginnings.push_back(std::string(i, ' ') + sample + " ..longer suffix");
  for (View pattern :
       {R"(\b(?:int|char|class)\b)", R"((?i)\b(?:int|char|class)\b)",
        R"(\b(?:int|char|class)\b!)", R"((?:int|char|class)$)"})
    check(pattern, beginnings);

  // The final boundary can be valid even when a required field fails.
  // Test all positions, including the first byte after the last field.
  std::vector<std::string> anchored;
  for (std::string sample : {"abc12", "abcdefghi", "abcdefgh!j", "abc12!",
                             "abcdefghij", "abcdefghijklmnopqrst9!"}) {
    for (size_t i = 0; i <= sample.size(); ++i) {
      anchored.push_back(sample.substr(0, i));
      if (i == sample.size()) break;
      for (auto c : {' ', '\0', '\xff', '0', '_'}) {
        auto changed = sample;
        changed[i] = c;
        anchored.push_back(changed);
      }
    }
  }
  for (View pattern : {R"(^(?<word>\S{8})(\S)\b)", R"(^([a-z]{3})(\d{2})\b)",
                       R"(^([a-z]{20})(\d)\b)", R"(^(\w{1,5})(\w)\b)"})
    check(pattern, anchored);

  // Dense false positives for a three-byte literal can precede a real
  // match in the same packet. Check resumption after a consumed delimiter.
  std::vector<std::string> triples;
  for (size_t i = 0; i <= 66; ++i) {
    auto run = std::string(i, 'a');
    triples.push_back(run + "aba!aba aba!;aba!");
    triples.push_back(":" + run + "aba :ababa;aba!");
    triples.push_back("!" + run +
                      "a\xff"
                      "aaba!!aba!");
    triples.push_back(run + "aba!" + run + "aba");
  }
  for (View pattern : {R"(aba)", R"((?i)AbA)", R"([a-z]+aba)",
                       R"([:;][a-z]{0,12}aba[ !])", R"(![a-z]{0,21}aba!)"})
    check(pattern, triples);

  // Reject cross-branch pairs and partial literals conservatively.
  // Zero trips, exits *inside* a run, and the distinction between a
  // newline and absolute EOF can each change a surviving candidate.
  std::vector<std::string> continuations;
  for (size_t i : {0, 1, 7, 31, 32, 128, 256, 1025}) {
    auto prefix = "#az #acQ #a# #" + std::string(i, ' ');
    for (auto end : {"ab", "abcd", "cd\n", "acx", "abc ", "cf!", "abX"})
      continuations.push_back(prefix + end);
    continuations.push_back("#" + std::string(i, 'a') + "abb");
  }
  for (View pattern :
       {R"(#(?:ab|cd|ef)(?:\s|$))", R"((?m)#(?:ab|cd|ef)(?:\s|$))",
        R"(#\s*?(?:abc|cd|ef))", R"(#[a-d]*?(?:ab|cb)\w)",
        R"(#[a-d]*ab[b-d]{1,4})", R"(#[a-d#]*ab[b-d]{1,4})",
        R"(#(?:ab|cd|ef|gh|ij|kl|mn|op|qr))"})
    check(pattern, continuations);

  // A match can end at either byte of a composed transition. Exercise
  // both alignments, end-of-input, restarting at a word or line boundary,
  // and alternatives whose earlier path reads past the accepted suffix.
  std::vector<std::string> records;
  for (unsigned i = 0; i < 5; ++i) {
    std::string s(i, '#');
    while (s.size() < 2200) {
      s += "  int sample = 1; class short id word\n"
           "float parameter2 = 1234; abc aab\n"
           "192.0.2.1 203.0.113.125 1.2222.3.4 0.0.0.0\n"
           "foofoobar foo#abcfoo!  abcde AGENT worker ";
      s += "\"app\": \"ok\", \"alias\":false, \"k\":\"error\"\n";
      s += i & 1 ? "\x00\x80\xff"s : "\n";
    }
    records.push_back(s + "foo");
    records.push_back(s + "a\nabc");
    records.push_back(s + "a#za");
  }
  for (View pattern :
       {R"((?m)^\s*(?:int|float)\s+(\w+))", R"(\b(?:class|short|id)\b)",
        R"((?i)agent|app|alias|id|if|int|float|continue|short|class)",
        R"((?:\d{1,3}\.){3}\d{1,3})", R"((?:foo|foobar)(?:abc)?(!|#))",
        R"((?m)^(?:\w+|#*)\s+\w+$)", R"(\b(?:a|abc|abcde)\b)",
        R"json("([a-z_]+)":\s*(?:false|null|"(?:error|fail)"))json",
        R"((foo.*?z|foo))", R"((a.*z|a))", R"(a.*?z|a)", R"((?m)^(?:a|abc)$)",
        R"(ab(?:abab)*a?)", R"(\x00(?:\xff|\x80)+|\x80\w)",
        R"(\b([a-z]{1,5})(?:b|c)?\b)"})
    check(pattern, records);

  // The first byte of an optional field can start another match
  // when the field fails. Cover every alignment of the failed edge,
  // an unfinished field at EOF, and non-equivalent predecessor bytes.
  std::vector<std::string> retry;
  for (size_t i = 0; i < 8; ++i) {
    std::string text(i, ' ');
    while (text.size() < 1100)
      text += "/a/b /a/? /a//b /a:a /a/c /a/a /a:d /a/b/ab ";
    retry.push_back(text + "/a/");
    retry.push_back(text + "/a/a");
  }
  for (View pattern :
       {R"(/([a-z]+)(?:/([a-z]+))?)", R"(/a(?:/b)?)", R"(/a(?:[/:]b)?)",
        R"(/a(?:(?:/|:)b)?)", R"(/a(?:/b)?\b)", R"(/a(?:/bb)?)"})
    check(pattern, retry);

  // A projected key must fit even the shortest arm. Probe each lane
  // with colliding keys, a truncated last arm and a greedy class tail.
  {
    std::vector<std::string> haystacks;
    for (unsigned i = 0; i < 80; ++i) {
      std::string pad(i, '#');
      haystacks.push_back(pad + "AzcDabcDabDxxAbcBxyFghi");
      haystacks.push_back(pad + "abcxfbcgabcdeBxyab");
      haystacks.push_back("Bxyabc" + pad + "bcf");
      haystacks.push_back("AzcBzy" + pad + "AbcdeBxy");
      haystacks.push_back("AzcBzy" + pad + "AbcdeBx");
      haystacks.push_back(pad +
                          "Q\x00x"
                          "Q\x00z"
                          "R\xff!"s);
    }
    for (View pattern :
         {"abcde|bcf", "Bxy|abcde", "Abcde|Bxy", "Abc[a-z]+|Bxy[a-z]+",
          "Abcde|Abc|Bxy|Fghi", "Bxy|Dab|Fghi|Abcde", "Dabc|Abcde|Fghi|Bxyz",
          R"(Q\x00z|R\xff!|S!!)"})
      check(pattern, haystacks);
    static_agrees<"Abcde|Bxy">(haystacks);
    static_agrees<"Abcde|Abc|Bxy|Fghi">(haystacks);
  }

  // A pair of scalar-ending keys may look seven bytes beyond the
  // first lane. Exercise the exact SIMD seam with truncated input.
  std::vector<std::string> multilingual;
  for (unsigned i = 0; i < 72; ++i) {
    auto prefix = std::string(i, char(0x97));
    for (auto word :
         {"🇦🇺", "🇫🇷", "🇬🇷", "日時", "受信", "送信", "ου", "по", "éc"})
      multilingual.push_back(prefix + word);
    multilingual.push_back(prefix + "\xf0\x9f\x87\xa6\xf0\x9f\x87");
    multilingual.push_back(prefix + "🇯🇵🇬🇷🇦🇺");
    for (auto word : {"αβγ", "дом", "éèê", "日本語", "送信中", "夏目漱石"}) {
      multilingual.push_back(prefix + word + std::string(64, 'x'));
      auto last = View(word);
      multilingual.push_back(prefix +
                             std::string(last.substr(0, last.size() - 1)));
    }
  }
  for (View pattern : {"🇦🇺|🇫🇷|🇬🇷", "日時|受信|送信", "ου|по|éc", "αβγ|дом|éèê",
                       "日本語|送信中|夏目漱石", "🧶test|🚗testa|👋hello"})
    check(pattern, multilingual);
  static_agrees<"🇦🇺|🇫🇷|🇬🇷">(multilingual);
  static_agrees<"αβγ|дом|éèê">(multilingual);
  static_agrees<R"(alpha/x/|bravo/y/)">(choices);
  static_agrees<R"(\b\d{2,4}\b)">(inputs);

  // Repetition limits can split into several optional exits. A class
  // overlapping its delimiter must keep the fallback verifier.
  std::vector<std::string> fields;
  for (unsigned i = 0; i <= 36; ++i) {
    auto token = "X" + std::string(i, 'a') + "!";
    fields.push_back(token);
    fields.push_back(".." + token + "Xb!" + token);
    fields.push_back(std::string(257, 'X') + token + "!");
  }
  for (View pattern :
       {R"(X[a-z]+!)", R"(X[a-z]+?!)", R"(X[a-z]{1,4}!)", R"(X[a-z]{2,6}?!)",
        R"(X[a-z]{3,}!)", R"(X[a-z]{1,32}!)", R"(X[a-z]{2}!)", R"(X[a-z]{0,4}!)",
        R"(X[a-zX]{1,5}!)", R"(X[a-z!]{1,5}!)", R"(^X[a-z]{2,6}!$)",
        R"((X[a-z]{1,6}?!))"})
    check(pattern, fields);
  static_agrees<R"(X[a-z]{2,6}?!)">(fields);
  static_agrees<R"((X[a-z]{1,6}?!))">(fields);

  // Repeated signatures include borders that cross the SIMD load seam.
  // Vary alignment, the exact tail length and the last byte of a match.
  for (std::string word : {"aa", "aaa", "abab", "ababa", "abcabc", "baaa",
                           "token", "abbaabba", "abcdeABCDEF", "abcdefXhijkl",
                           "Ae", "END", "aXa", "AA", "a1a", "1234567"}) {
    std::vector<std::string> subjects;
    for (unsigned t = 0; t < 32; ++t) {
      std::string s(t, '!');
      while (s.size() < 256 + t) s += word;
      s += word.substr(0, t % word.size());
      subjects.push_back(s);
      for (size_t i = 0; i < s.size(); ++i)
        if (random() % 8 == 0) s[i] = char(random());
      subjects.push_back(s);
      auto near = word;
      near[t % word.size()] = '?';
      std::string misses;
      while (misses.size() < 260 + t) misses += near;
      subjects.push_back(misses);
      subjects.push_back(misses + word);
    }
    check(word, subjects);
    if (word.size() == 3) check("(?i)" + word, subjects);
  }
  check(R"(\xff\x00\xff)", std::array<std::string, 2>{std::string(513, '\xff'),
                                                      std::string(513, '\0')});
  std::cout << comparisons << " byte search and range checks\n";
}

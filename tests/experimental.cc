#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <random>
#include <rexc/experimental/engines.hh>
#include <string>
#include <string_view>
#include <vector>

#include "../bench/edges/byte_sets.hh"

using namespace rexc::experimental;

void check_literal_sets() {
  std::mt19937 rng(2718);
  auto check = [&](const std::vector<std::string>& keys) {
    std::vector<std::string_view> views(keys.begin(), keys.end());
    RegexSet set(views);
    // Cross both SIMD block seams and the byte-sized generation wrap.
    for (unsigned i = 0; i < 320; ++i) {
      std::string input(i % 129, ' ');
      for (auto& c : input) c = char(rng() % 256);
      if (i % 3) input += keys[i % keys.size()];
      if (i % 5) input += keys[rng() % keys.size()];
      std::vector<std::size_t> expected;
      for (std::size_t j = 0; j < keys.size(); ++j)
        if (input.find(keys[j]) != std::string::npos) expected.push_back(j);
      assert(set.matches(input) == expected);
    }
  };
  for (unsigned width : {1, 2, 3, 4, 5})
    for (int base : {0, 250, -1}) {
      std::vector<std::string> keys;
      for (unsigned i = 0; i < 24; ++i) {
        std::string key;
        for (unsigned j = 0; j < width; ++j)
          key += base < 0 ? (rng() % 2 ? 'z' : '\0') : char(base + rng() % 6);
        keys.push_back(key);
      }
      keys.push_back(keys.front());
      check(keys);
    }
  // Equal and varying lengths cover all alignments of the four-byte
  // filter, including exact end-of-input hits. Repeated leading bytes
  // intentionally admit many false candidates.
  for (unsigned width = 5; width <= 12; ++width) {
    std::vector<std::string> keys;
    for (int i = 0; i < 96; ++i) {
      std::string key = i % 3 ? "" : "head";
      auto length = width + i % 3;
      while (key.size() < length) key += char('a' + rng() % 26);
      keys.push_back(key);
    }
    check(keys);
  }
}

void check_sets() {
  using namespace std::literals;
  using Views = std::vector<std::string_view>;
  auto check = [](Views patterns, const std::vector<std::string>& inputs) {
    RegexSet set(patterns);
    std::vector<rexc::bytes::Regex> individual;
    for (auto pattern : patterns) {
      auto re = rexc::bytes::compile(pattern, rexc::no_jit);
      assert(re);
      individual.push_back(*re);
    }
    for (auto& text : inputs) {
      std::vector<size_t> want;
      for (size_t i = 0; i < patterns.size(); ++i)
        if (individual[i].contains(text)) want.push_back(i);
      assert(set.matches(text) == want);
      assert(set.matches(text) == want);
    }
  };
  check({}, {"", "abc"});
  check({"a", "aa", "aaa", "a", "(a+?)", "ba", "ab", "b|a", "", "^$", "^a", "b$",
         R"(\ba\b)", R"((?m)^a+$)", R"((?:a*)*b)", R"(\x00+)", R"([^\x00]+$)"},
        {"", "aba", "aaa", "a\nb", "aa\na\nab", "ab\0ba"s, "\xff a\nb"});
  edges::each_byte_set(67, 129, [&](auto, const auto& workload) {
    const auto& [patterns, text] = workload;
    check(Views(patterns.begin(), patterns.end()), {text, "", text.substr(1)});
  });
  std::vector<std::string> contexts;
  for (unsigned n : {0, 1, 15, 31, 32, 33, 63, 64, 65, 127, 255}) {
    std::string text(n, ' ');
    contexts.push_back(text + "a-b xy-\0:X"s);
    contexts.push_back(text + "m-bb!!xa-b\nxy-bb\na-9");
    contexts.push_back(text + "a-\nx-bb\nabc-12");
    contexts.push_back(text + "b!\0\0-bb\n"s);
  }
  check({"a-b", "a-(b?)", "xy-.", "m-b+", "m-b+", "abc-\\d+", R"(xy-\x00)",
         R"(\x00-b+)"},
        contexts);
  check({R"(\ba-b)", R"(\bxy-b+)", R"(\bm-b+)", R"((?m)^abc-\d+$)"}, contexts);
  check({R"((?m)^a-\d+)", R"(^b)", R"((?m)^xy-b+$)", R"((?m)^x-b?)"}, contexts);
  check({R"((a|xy)-b)", R"([a-z]-(?:\d|b)+)", R"(\b(m|xyz)-b+)",
         R"((?:\x00|!|X)-bb)"},
        contexts);
  check({R"((?m)^\s*node-\d+)", R"((?m)^[ \t]*note)", R"((?m)^ *JSON)"},
        {"node-7", "  node-45\n\t note \n JSON", "x node-42\nn\n\n  node-12",
         "note\nJSON\nnode-11\n", " \n\t\nnot-a-note", "\r\n  node-1"});
  check({R"((?m)^\s*a)", R"((?m)^[ \t]*?b$)"},
        {" ", "\t b\na", "b\n  a\n\t b", " a", "b", "ba\n \na"});
  check({R"([a-z]{2,6}-[0-9]+)", R"(bb-xy?)", R"(aa?-x[0-9]+)", R"(ab??-a)",
         R"(abcd-12)"},
        {"ab-11", "abcde-12", "a-x2", "aa-x3", "a-a", "bb-xy", "xxabcd-12"});
  for (int size : {100, 1000}) {
    std::vector<std::string> sources;
    for (int i = 0; i < size; ++i)
      sources.push_back("id" + std::to_string(i) + "[0-9]+");
    Views patterns(sources.begin(), sources.end());
    check(patterns, {"id1234567/id452/id9994", "id9994", "no match"});
  }
  // More than 8192 distinct active subsets force a mid-scan handoff.
  std::string binary;
  std::mt19937 random(740);
  for (int i = 0; i < 30000; i++) binary += random() % 2 ? 'a' : 'b';
  check({"[ab]*a[ab]{16}z", "z$", "[ab]*b[ab]{15}z", "zz$"},
        {binary + "az", binary + "zz"});
  try {
    RegexSet bad(Views{"first", "("});
    assert(false);
  } catch (rexc::Error) {
  }
}

int main() {
  check_literal_sets();
  check_sets();
  std::mt19937 rng(704);
  for (auto pattern : {"", "a+b*", "a[^!]*!", "(?:a|b|cd)*abcd",
                       R"(^\b[a-z]+\b$)", R"(a[\x80-\xff]*b)"}) {
    LoopDfa loop(pattern);
    auto ref = rexc::bytes::compile(pattern, rexc::no_jit);
    assert(ref);
#if (defined(__SSSE3__) || (defined(__aarch64__) && defined(__ARM_NEON) && \
                            defined(__AARCH64EL__))) &&                    \
    !defined(REXC_DISABLE_SIMD)
    ChunkDfa chunks(pattern);
#endif
    for (int i = 0; i < 512; ++i) {
      std::string s;
      for (int j = 0; j < i; ++j)
        s += i % 2 ? char(rng() % 256) : "abcd"[rng() % 4];
      if (i % 3 == 0) s = "a" + std::string(i, char(0xe0)) + "b";
      bool expected = ref->test(s);
      assert(loop.test(s) == expected);
#if (defined(__SSSE3__) || (defined(__aarch64__) && defined(__ARM_NEON) && \
                            defined(__AARCH64EL__))) &&                    \
    !defined(REXC_DISABLE_SIMD)
      assert(chunks.test(s) == expected);
#endif
    }
  }
#if (defined(__SSSE3__) || (defined(__aarch64__) && defined(__ARM_NEON) && \
                            defined(__AARCH64EL__))) &&                    \
    !defined(REXC_DISABLE_SIMD)
  std::vector<std::string> dict;
  for (int i = 0; i < 1000; ++i)
    dict.push_back(std::string(3, char(i)) + std::to_string(i));
  Dictionary words(dict);
  for (int i = 0; i < 1000; ++i) {
    auto text = std::string(i % 70, '_') + dict[i];
    auto best = text.npos;
    for (auto& w : dict) best = std::min(best, text.find(w));
    assert(words.find(text) == best);
  }
#endif
  try {
    TaggedDfa bad("(a+)a");
    assert(false);
  } catch (rexc::Error) {
  }
  try {
    TaggedDfa excessive("(a)(b)(c)(d)(e)(f)(g)(h)(i+)");
    assert(false);
  } catch (rexc::Error e) {
    assert(e.detail.find("eight captures") != std::string_view::npos);
  }
  if (std::getenv("REXC_REQUIRE_JIT")) {
    TaggedDfa lazy("(a*?)(b+?)!");
    auto captured = lazy.match("aaabb!");
    assert(captured && (*captured)[1] == "aaa" && (*captured)[2] == "bb");
    assert(!lazy.match("aaabb"));
    TaggedDfa maximum("(a)(b)(c)(d)(e)(f)(g)(h+)");
    assert((*maximum.match("abcdefghh"))[8] == "hh");
    for (auto pat :
         {"(a+):([bc]*)", "([^:]+):([^!]+)!", "(a*)(b+)", "((a+):([bc]+))"}) {
      TaggedDfa tags(pat);
      auto re = rexc::bytes::compile(pat);
      for (int i = 0; i < 1024; ++i) {
        auto s = std::string(i % 20, 'a') + (i % 3 ? ":" : "") +
                 std::string(i % 9, 'b') + (i % 2 ? "" : "!");
        auto result = tags.match(s);
        auto ref = re->match(s);
        assert(bool(result) == bool(ref));
        if (result)
          for (size_t j = 0; j <= re->capture_count(); ++j) {
            assert((*result)[j] == ref[j]);
            assert((*result)[j]->data() == ref[j]->data());
          }
      }
    }
  }
}

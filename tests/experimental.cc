#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdlib>
#include <random>
#include <rexc/experimental.hh>

using namespace rexc::experimental;

int main() {
  std::mt19937 rng(704);
  for (auto pattern : {"", "a+b*", "a[^!]*!", "(?:a|b|cd)*abcd",
                       R"(^\b[a-z]+\b$)", R"(a[\x80-\xff]*b)"}) {
    LoopDfa loop(pattern);
    auto ref = rexc::bytes::compile(pattern, rexc::Backend::no_jit);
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

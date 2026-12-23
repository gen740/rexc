#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
static std::size_t calls;
#define REXC_MALLOC(n) (++::calls, std::malloc(n))
#define REXC_FREE(p) std::free(p)
#include <rexc/bytes.hh>
#include <rexc/diagnostics.hh>

namespace {

struct Case {
  const char* name;
  const char* pattern;
  const char* good;
};

constexpr Case cases[] = {
    {"digits", R"(\d+)", "012345"},
    {"literal", "status-ready", "status-ready"},
    {"date", "[0-9]{4}-[0-9]{2}-[0-9]{2}", "2026-12-14"},
    {"captures", R"((?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2}))",
     "2026-12-14"},
    {"code", "ERROR-[0-9]{4}", "ERROR-1234"},
    {"identifier", "[A-Za-z_][A-Za-z0-9_]*", "a123"},
    {"tagged-pair", "^([a-z]+):([0-9]+)$", "port:8080"},
    {"tagged-chain", "^([a-z]+):([0-9]+)-([A-Z]+) ([a-z]+) ([0-9]+) ([a-z]+)$",
     "task:830-OK retry 42 done"},
    {"tagged-mixed", "^([a-zA-Z_]+):([0-9]+)$", "http_Port:443"},
    {"tagged-word", R"(^(\w+):(\w+)$)", "key_123:01234"},
    {"tagged-negated", R"(^([^:]+):([^!]+)$)", "port:8080"},
    {"tagged-log",
     R"re(^(\S+) (\S+) (\S+) \[([^\]]+)\] "([^"]+)" (\d+) (\d+)$)re",
     R"re(127.0.0.1 - user [09:10] "GET / HTTP/1.1" 200 1024)re"},
    {"alternation",
     "WARN:|ERROR:|FATAL:|PANIC:|DENY:|RETRY:|TIMEOUT:|DROP:", "DROP:"},
    {"bounded", R"(["'][^"']{0,30}[?!.]["'])", R"("OK!")"},
    {"overlap", "[ -~]*ABCDEFGHIJKLMNOPQRSTUVWXYZ.*",
     "xxABCDEFGHIJKLMNOPQRSTUVWXYZ"},
    {"wide", "([a-z]+|[0-9]+):[^;]{0,72};", "item:42;"},
    {"lines", "(?m)^.+$", "one line"},
    {"nested", "(ab|a)+[0-9]*", "aba123"}};

}  // namespace

void* operator new(std::size_t n) {
  ++calls;
  if (auto* ptr = std::malloc(n ? n : 1)) return ptr;
  throw std::bad_alloc{};
}

void operator delete(void* p) noexcept { std::free(p); }

void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
  using Clock = std::chrono::steady_clock;
  std::cout << "case,median_ns,p25_ns,p75_ns,new_calls,code_bytes,compile_"
               "search_ns,compile_test_ns\n";
  for (auto c : cases) {
    std::array<long long, 1001> times, search, test;
    // Each first operation gets a fresh expression. Stop before destruction.
    auto combined = [&](bool full) {
      auto begin = Clock::now();
      auto re = rexc::bytes::compile(c.pattern);
      if (!re || !(full ? re->test(c.good) : bool(re->search(c.good))))
        std::abort();
      return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() -
                                                                  begin)
          .count();
    };
    std::size_t alloc = 0, bytes = 0;
    for (int i = -32; i < int(times.size()); ++i) {
      auto before = calls;
      auto begin = Clock::now();
      auto re = rexc::bytes::compile(c.pattern);
      auto elapsed = Clock::now() - begin;
      alloc = calls - before;
      if (!re || !re->test(c.good) || re->test("")) return 1;
      bytes = rexc::diagnostics::code_size(*re);
      auto first_search = combined(false);
      auto first_test = combined(true);
      if (i >= 0) {
        search[i] = first_search;
        test[i] = first_test;
        times[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed)
                       .count();
      }
    }
    std::sort(times.begin(), times.end());
    std::sort(search.begin(), search.end());
    std::sort(test.begin(), test.end());
    std::cout << c.name << ',' << times[500] << ',' << times[250] << ','
              << times[750] << ',' << alloc << ',' << bytes << ',' << search[500]
              << ',' << test[500] << '\n';
  }
}

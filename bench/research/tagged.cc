#include <rexc/experimental/engines.hh>
#include <string>
#include <string_view>

#include "time.hh"
using View = std::string_view;
using namespace research;

int main() {
  View pattern =
      R"pat(([0-9.]+) - - \[([^\]]+)\] "([A-Z]+) ([^ "]+)" ([0-9]+))pat";
  std::string row =
      "127.0.0.1 - - [14/Dec/2026:14:00:01 +0000] \"GET /docs/index.html\" 200";
  auto re = rexc::bytes::compile(pattern);
  rexc::experimental::TaggedDfa wrapped(pattern);
  auto check = [&](View v) {
    auto expected = re->match(v);
    auto actual = wrapped.match(v);
    if (bool(actual) != bool(expected)) std::abort();
    if (!actual) return;
    for (size_t i = 0; i <= re->capture_count(); ++i) {
      auto group = expected[i];
      if (group != (*actual)[i] ||
          (group && group->data() != (*actual)[i]->data()))
        std::abort();
    }
  };
  for (size_t i = 0; i < row.size(); ++i) {
    check(View(row).substr(0, i));
    for (int c = 0; c < 256; ++c) {
      auto t = row;
      t[i] = char(c);
      check(t);
    }
  }
  check(row);
  measure("default-match", row.size(), 1, [&] { return bool(re->match(row)); });
  measure("tagged-groups", row.size(), 1, [&] {
    auto groups = wrapped.match(row);
    asm volatile("" ::"m"(groups) : "memory");
    return bool(groups);
  });
}

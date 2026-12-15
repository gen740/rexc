#include <random>
#include <rexc/experimental.hh>

#include "time.hh"
using namespace rexc::experimental::impl;
using namespace research;

int main() {
  View pattern =
      R"pat(([0-9.]+) - - \[([^\]]+)\] "([A-Z]+) ([^ "]+)" ([0-9]+))pat";
  std::string row =
      "127.0.0.1 - - [14/Dec/2026:14:00:01 +0000] \"GET /docs/index.html\" 200";
  auto p = Compiler{pattern}.build();
  auto re = rexc::bytes::compile(pattern);
  rexc::experimental::TaggedDfa wrapped(pattern);
  Tagged td;
  if (!td.build(p)) std::abort();
  std::vector<size_t> scratch(4 * p.code.size() * p.names.size());
  auto check = [&](View v) {
    Capture out[33]{};
    execute(p, v, Mode::full, 0, scratch.data(), out);
    if (td.match(v) != bool(out[0])) std::abort();
    if (out[0])
      for (size_t i = 0; i < p.names.size(); ++i)
        if (!out[i] || out[i]->data() != v.data() + td.tags[2 * i] ||
            out[i]->size() != td.tags[2 * i + 1] - td.tags[2 * i])
          std::abort();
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
  measure("thompson", row.size(), 1, [&] {
    Capture out[33]{};
    execute(p, row, Mode::full, 0, scratch.data(), out);
    return bool(out[0]);
  });
  measure("default-match", row.size(), 1, [&] { return bool(re->match(row)); });
  measure("tagged-groups", row.size(), 1, [&] {
    auto groups = wrapped.match(row);
    asm volatile("" ::"m"(groups) : "memory");
    return bool(groups);
  });
  measure("tagged-jit", row.size(), 1, [&] { return td.match(row); });
}

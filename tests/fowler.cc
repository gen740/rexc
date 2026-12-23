#include <iostream>
#include <iterator>
#include <rexc/bytes.hh>
#include <string_view>
#include <vector>

namespace {

using namespace std::literals;
using View = std::string_view;

struct Span {
  int begin, end;
};

struct Test {
  View name, pattern, text;
  bool anchored;
  std::vector<Span> groups;
};

const Test suite[] = {
#include "fowler.inc"
};

bool check(const Test& t) {
  auto r = rexc::bytes::compile(t.pattern);
  if (!r) {
    std::cerr << "compile " << r.error().detail << " ";
    return false;
  }
  auto m = t.anchored ? r->prefix(t.text) : r->search(t.text);
  if (bool(m) != !t.groups.empty()) return false;
  for (size_t i = 0; i < t.groups.size(); ++i) {
    auto [start, end] = t.groups[i];
    auto v = m[i];
    int a = v ? int(v->data() - t.text.data()) : -1;
    int b = v ? a + int(v->size()) : -1;
    if (a != start || b != end) {
      std::cerr << "group " << i << " expected " << start << "," << end
                << " got " << a << "," << b << " ";
      return false;
    }
  }
  if (r->test(t.text) != bool(r->match(t.text))) return false;
  return true;
}

}  // namespace

int main() {
  static_assert(std::size(suite) == 345);
  int failed = 0;
  for (auto& t : suite)
    if (!check(t)) {
      ++failed;
      std::cerr << t.name << " /" << t.pattern << "/ " << t.text << "\n";
    }
  std::cout << "Fowler: " << std::size(suite) - failed << "/" << std::size(suite)
            << " passed\n";
  return failed != 0;
}

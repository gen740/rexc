#include <rexc/diagnostics.hh>
#include <rexc/dynamic.hh>
#include <string>

#include "time.hh"

// Each text has a dead prefix, a long repeated path and one late accept.
// Exercise matching through the public wrappers, including Unicode matching.
int main() {
  for (bool native : {false, true}) {
    std::string text = ".." + std::string(128 * 1024, 'x') + "!";
    auto bytes = native
                     ? rexc::bytes::compile("(?:[a-z]+!|[0-9]+#)")
                     : rexc::bytes::compile("(?:[a-z]+!|[0-9]+#)", rexc::no_jit);
    if (!bytes) std::abort();
    auto before = rexc::diagnostics::code_size(*bytes);
    research::measure(native ? "byte-auto" : "byte-portable", text.size(),
                      text.size() - 2,
                      [&] { return bytes->search(text).view().size(); });
    if (native && std::getenv("REXC_REQUIRE_JIT") &&
        rexc::diagnostics::code_size(*bytes) <= before)
      std::abort();
    std::string kana = "\n";
    for (int i = 0; i < 43690; ++i) kana += "あ";
    kana += "!";
    auto utf8 =
        native ? rexc::compile(".+!") : rexc::compile(".+!", rexc::no_jit);
    if (!utf8) std::abort();
    research::measure(native ? "utf8-auto" : "utf8-portable", kana.size(),
                      kana.size() - 1,
                      [&] { return utf8->search(kana).view().size(); });
  }
}

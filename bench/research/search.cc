#include <rexc/detail/utf8.hh>
#include <string>

#include "time.hh"

// Each text has a dead prefix, a long repeated path and one late accept.
// Exercise matching through the public wrappers, including UTF-8 validation.
int main() {
  for (auto backend : {rexc::Backend::no_jit, rexc::Backend::automatic}) {
    auto native = backend == rexc::Backend::automatic;
    std::string text = ".." + std::string(128 * 1024, 'x') + "!";
    auto bytes = rexc::bytes::compile("(?:[a-z]+!|[0-9]+#)", backend);
    if (!bytes) std::abort();
    auto before = bytes->code_size();
    research::measure(native ? "byte-auto" : "byte-portable", text.size(),
                      text.size() - 2,
                      [&] { return bytes->search(text).view().size(); });
    if (native && std::getenv("REXC_REQUIRE_JIT") &&
        bytes->code_size() <= before)
      std::abort();
    std::string kana = "\n";
    for (int i = 0; i < 43690; ++i) kana += "あ";
    kana += "!";
    auto utf8 = rexc::utf8::compile(".+!", backend);
    if (!utf8) std::abort();
    research::measure(native ? "utf8-auto" : "utf8-portable", kana.size(),
                      kana.size() - 1,
                      [&] { return utf8->search(kana).view().size(); });
  }
}

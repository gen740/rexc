#include <rexc/detail/utf8.hh>

#include "time.hh"

int main() {
  std::string text;
  for (int i = 0; i < 8192; ++i) text += "abcあいう🦊 ";
  auto count = [&](const auto& re) {
    size_t n = 0;
    for (const auto& m : re.find_all(text)) n += bool(m);
    return n;
  };
  auto dot = rexc::utf8::compile(".");
  auto kana = rexc::utf8::compile("[ぁ-ん]+");
  using research::measure;
  measure("byte-dot", text.size(), text.size(),
          [&] { return count(rexc::bytes::regex<".">); });
  measure("utf8-validate", text.size(), 1,
          [&] { return rexc::utf8::impl::valid(text); });
  measure("utf8-static-dot", text.size(), 8 * 8192,
          [&] { return count(rexc::utf8::regex<".">); });
  measure("utf8-dynamic-dot", text.size(), 8 * 8192,
          [&] { return count(*dot); });
  measure("utf8-static-kana", text.size(), 8192,
          [&] { return count(rexc::utf8::regex<"[ぁ-ん]+">); });
  measure("utf8-dynamic-kana", text.size(), 8192, [&] { return count(*kana); });
}

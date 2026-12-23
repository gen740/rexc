#include <rexc/rexc.hh>
#include <string>

#include "time.hh"

int main() {
  std::string text;
  for (int i = 0; i < 8192; ++i) text += "abcあいう🦊 ";
  auto dot = rexc::compile(".");
  auto kana = rexc::compile("[ぁ-ん]+");
  using research::measure;
  measure("byte-dot", text.size(), text.size(),
          [&] { return rexc::bytes::regex<".">.find_all(text).count(); });
  measure("utf8-static-dot", text.size(), 8 * 8192,
          [&] { return rexc::regex<".">.find_all(text).count(); });
  measure("utf8-dynamic-dot", text.size(), 8 * 8192,
          [&] { return dot->find_all(text).count(); });
  measure("utf8-static-kana", text.size(), 8192,
          [&] { return rexc::regex<"[ぁ-ん]+">.find_all(text).count(); });
  measure("utf8-dynamic-kana", text.size(), 8192,
          [&] { return kana->find_all(text).count(); });
}

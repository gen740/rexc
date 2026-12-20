#pragma once
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace edges {

struct SetCase {
  std::vector<std::string> patterns;
  std::string text;
};

// Shared prefixes, unrelated tokens, first-byte collisions, ASCII
// boundary context and a line anchor exercise different kinds of starts.
// Shorter IDs may match a longer ID, so compare full ordered ID lists.
inline SetCase log_set(std::string_view name, unsigned n, unsigned lines) {
  SetCase result;
  auto prefix = [&](unsigned i) -> std::string {
    if (name == "codes")
      return std::string{char('A' + i % 26), char('A' + (i / 26) % 26)};
    if (name == "tokens")
      return std::string{char('A' + i % 26), char('A' + (i / 26) % 26), '-'};
    if (name == "near") return i % 2 ? "service-" : "status-";
    if (name == "boundary") return i % 2 ? "item-" : "req-";
    if (name == "line") return i % 2 ? "accept-" : "deny-";
    if (name == "verbs") return i % 2 ? "patch /" : "put /";
    return i % 2 ? "ID-" : "RQ-";
  };
  for (unsigned i = 0; i < n; ++i) {
    auto pattern = prefix(i) + std::to_string(i) + "[0-9]+";
    if (name == "verbs")
      pattern = "(?:put|patch|delete|post) /" + std::to_string(i) + "[0-9]+";
    if (name == "boundary") pattern = R"(\b)" + pattern + R"(\b)";
    if (name == "line") pattern = "(?m)^" + pattern;
    result.patterns.push_back(pattern);
  }
  std::mt19937 rng(17);
  for (unsigned i = 0; i < lines; ++i) {
    if (name != "line") result.text += "audit service finished request ";
    if (name == "boundary") result.text += "xreq-15724 item-25724y ";
    if (name == "near") result.text += "service-ok status-known ";
    if (name == "dense" || i % 128 == 0) {
      auto k = rng() % n;
      result.text += prefix(k) + std::to_string(k) + "724";
    }
    if (name == "line") result.text += "audit service accept-1724";
    result.text += " status=ok\n";
  }
  return result;
}

// Fill the alphabet of initial bytes, then vary the amount of evidence
// available later in the same key. Two- and three-letter dictionaries
// intentionally include duplicates and incidental matches in the prose.
inline SetCase identifier_set(std::string_view name, unsigned n,
                              unsigned lines) {
  SetCase result;
  std::mt19937 rng(272);
  auto word = [&](unsigned length) {
    std::string letters;
    for (unsigned i = 0; i < length; ++i) letters += char('a' + rng() % 26);
    return letters;
  };
  std::vector<std::string> tokens;
  for (unsigned i = 0; i < n; ++i) {
    auto id = std::to_string(i);
    auto key = word(7);
    std::string token = key, pattern = key;
    if (name == "folded") {
      token = "metric-" + id;
      pattern = "(?i)metric-" + id + "[0-9]+";
    } else if (name == "common-header") {
      token = "the " + key;
      pattern = token + "[0-9]+";
    } else if (name == "indent") {
      token = "    node-" + id;
      pattern = R"((?m)^\s*node-)" + id + "[0-9]+";
    } else if (name == "bigrams" || name == "trigrams") {
      pattern = token = key.substr(0, name == "bigrams" ? 2 : 3);
    } else if (name == "fields") {
      token = "data-" + id;
      pattern = R"([a-z]{2,6}-)" + id + "[0-9]+";
    } else if (name == "random-id") {
      token += id;
      pattern = token + "[0-9]+";
    }
    result.patterns.push_back(pattern);
    tokens.push_back(token);
  }
  for (unsigned i = 0; i < lines; ++i) {
    if (name == "indent")
      result.text +=
          i % 3 ? "  report layout starts " : "    work entry created ";
    else if (name == "random-id")
      result.text += word(45);
    else
      result.text +=
          "data from the emulator module there again left path /user/path ";
    if (i % 128 == 0) {
      if (name == "indent") result.text += '\n';
      result.text += tokens[rng() % tokens.size()] + "452";
    }
    result.text += " time=elapsed\n";
  }
  return result;
}

// Keep the comparison and the smaller correctness run on the same inputs.
inline void each_byte_set(unsigned n, unsigned lines, auto visit) {
  for (auto name : {"sparse", "dense", "tokens", "near", "boundary", "line",
                    "codes", "verbs"})
    visit(name, log_set(name, n, lines));
  for (auto name : {"dictionary", "bigrams", "trigrams", "common-header",
                    "indent", "fields", "random-id", "folded"})
    visit(name, identifier_set(name, n, lines));
}

}  // namespace edges

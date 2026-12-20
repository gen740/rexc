#pragma once
#include "workloads.hh"

namespace edges {

// Non-periodic multilingual inputs. Expected spans come from how each
// subject is assembled, independently of the three engines.
inline std::vector<Case> text_cases() {
  std::vector<Case> cases;
  std::mt19937 rng(179);
  auto mix = [&](auto& alphabet, size_t n) {
    string text;
    while (n--) text += alphabet[rng() % std::size(alphabet)];
    return text;
  };
  constexpr string_view ascii[]{"a", "B", "t", "w", "x", "U", "P", "c", "z"};
  constexpr string_view greek[]{"λ", "Θ", "Φ", "ω", "β", "γ", "π", "Σ"};
  constexpr string_view kana[]{"ゆ", "き", "ら", "イ", "サ", "の", "ぬ", "ヌ"};
  constexpr string_view hangul[]{"가", "나", "다", "힣", "한", "글", "김"};
  constexpr string_view cjk[]{"水", "火", "青", "山", "学", "語", "日", "風"};
  constexpr string_view han4[]{"𠀀", "𠀅", "𠀿", "𠮷", "𠮟"};
  constexpr string_view all[]{"B", "δ", "Я", "読", "강", "𠮷", "इ", "ש"};
  constexpr string_view digits[]{"3", "4", "７", "９", "३", "٩", "๒", "𝟭"};
  auto word = mix(all, 4096);
  auto numbers = mix(digits, 4096);
  auto anchored = [&](string_view label, string_view pattern, const string& text,
                      Op op = Op::test) {
    cases.push_back({label, pattern, op, text, {{0, text.size()}}});
  };
  constexpr auto alpha = R"(\p{L}+:[0-9]{2})"sv;
  anchored("ascii-code", alpha, mix(ascii, 8192) + ":30");
  anchored("greek-code", alpha, mix(greek, 4096) + ":07");
  anchored("kana-code", alpha, mix(kana, 4096) + ":89");
  anchored("hangul-code", alpha, mix(hangul, 4096) + ":77");
  anchored("han-code", alpha, mix(cjk, 4096) + ":56");
  anchored("astral-code", alpha, mix(han4, 4096) + ":16");
  anchored("mixed-code", alpha, word + ":50");
  cases.push_back({"bad-code", alpha, Op::test, word + ":x0", {}});
  anchored("all-digits", R"(\p{N}+(?:\.\p{N}+)?)", numbers + ".８０", Op::match);
  anchored("long-id", R"(\p{L}+\s+\p{N}+)", word + " " + numbers, Op::match);
  anchored("non-space", R"(\S+:\s+\p{Nd}+)", word + ": 23", Op::match);
  anchored("unit-short", R"(\p{N}+(?:\.\p{N}+)?\s*\p{L}+)", "123.45 kg",
           Op::match);
  anchored("product-short", R"(\p{L}+-\p{N}{3,6})", "製品-２０２５", Op::match);
  anchored("address-short", R"(\p{sc=Han}+\p{N}+丁目)", "丸山３丁目", Op::match);
  cases.push_back({"title-prefix",
                   R"(\p{L}+\s+\p{N}{2})",
                   Op::prefix,
                   "第章 42 " + word,
                   {{0, 9}}});
  cases.push_back({"many-tags",
                   R"((\p{L}+)\s+(\p{N}+))",
                   Op::match,
                   word + " " + numbers,
                   {{0, word.size() + 1 + numbers.size()},
                    {0, word.size()},
                    {word.size() + 1, word.size() + 1 + numbers.size()}}});
  auto late = [&](string_view label, string_view pat, const string& before,
                  const string& match, Op op = Op::search) {
    cases.push_back({label,
                     pat,
                     op,
                     before + match + "!",
                     {{before.size(), before.size() + match.size()}}});
  };
  constexpr auto han = R"(\p{sc=Han}+\p{sc=Hiragana}{2,})"sv;
  constexpr auto invoice = R"(\p{L}{3,8}\s+\p{N}{2,4})"sv;
  constexpr auto spaced = R"(\p{L}+\s+\p{N}+)"sv;
  string narrative, ids, mixed_ids, words, titles, phrases;
  for (size_t i = 0; i < 1024; i++) {
    narrative += mix(cjk, 1 + rng() % 5) + (rng() % 2 ? "に、" : "を。");
    ids += mix(ascii, 3 + rng() % 8) + " " + mix(digits, 1) + " | ";
    mixed_ids +=
        mix(all, 1 + rng() % 6) + " " + mix(digits, 1 + rng() % 3) + ";";
    words += mix(all, 1 + rng() % 12) + " ";
    titles += mix(cjk, 1 + rng() % 3) + (rng() % 2 ? "かな。" : "がいる。");
    phrases += mix(ascii, 3 + rng() % 9) + " " + mix(greek, 2 + rng() % 6) + " ";
  }
  late("han-ascii", han, phrases, "飲もう");
  late("han-mixed", han, narrative, "見えた");
  late("bounded-id", invoice, ids, "部品番号 １２");
  late("number-late", spaced, phrases, "品物 １２");
  late("letter-literal", R"(\p{L}{2,8}::\p{N}+)", words, "語句::２");
  late("underscore", R"(\p{L}+_\p{L}+)", words, "νω_川", Op::contains);
  late("greek-joined", R"(\p{sc=Greek}+-\p{L}+)", phrases, "ΔΩ-水");
  late("cjk-joined", R"(\p{sc=Han}+\p{sc=Katakana}+)", narrative, "赤カブ");
  late("utf8-word", R"(\b東京\b)", words, "東京");
  late("currency", R"(\p{Sc}\p{N}+)", mixed_ids, "$１２", Op::contains);
  late("casefold", R"((?i)зима)", words, "ЗиМа");
  late("ellipsis", R"(\p{L}+…\p{L}+)", words, "言葉…日本語");
  cases.push_back({"number-none", spaced, Op::contains, phrases, {}});
  cases.push_back({"han-none", han, Op::search, narrative, {}});
  cases.push_back({"absent-token", R"(\p{L}+::\p{N}+)", Op::contains, ids, {}});
  cases.push_back(
      {"compact-words", R"(\b\w+\b)", Op::count, words, {}, false, 1024});
  cases.push_back({"mixed-ids", spaced, Op::count, mixed_ids, {}, false, 1024});
  cases.push_back({"many-titles", han, Op::count, titles, {}, false, 1024});
  cases.push_back(
      {"quoted", R"("[^"\n]+")", Op::count, "\"" + word + "\"", {}, false, 1});
  for (bool bytes : {false, true}) {
    auto body = mix(ascii, 8192);
    auto head = "key=123;"s;
    auto tail = head + body;
    cases.push_back({"greedy-before",
                     R"((key|tag)=(.*)(;|!))",
                     Op::search,
                     tail,
                     {{0, head.size()}, {0, 3}, {4, 7}, {7, 8}},
                     bytes});
    cases.push_back({"greedy-end",
                     R"((key|tag)=(.*)(;|!))",
                     Op::search,
                     tail + "!",
                     {{0, tail.size() + 1},
                      {0, 3},
                      {4, tail.size()},
                      {tail.size(), tail.size() + 1}},
                     bytes});
    cases.push_back({"greedy-none",
                     R"((key|tag)=(.*)(;|!))",
                     Op::search,
                     "key=" + body,
                     {},
                     bytes});
    cases.push_back({"lazy-end",
                     R"((key|tag)=(.*?)(;|!))",
                     Op::search,
                     "key=" + body + "!",
                     {{0, body.size() + 5},
                      {0, 3},
                      {4, body.size() + 4},
                      {body.size() + 4, body.size() + 5}},
                     bytes});
  }
  return cases;
}

}  // namespace edges

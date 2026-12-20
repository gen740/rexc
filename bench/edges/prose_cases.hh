#pragma once
#include "workloads.hh"

namespace edges {

// Larger alphabets, non-periodic prose, noisy delimiters and mixed scripts.
// Build expected byte spans alongside the subjects, without using regexes.
inline std::vector<Case> prose_cases() {
  std::vector<Case> cases;
  std::mt19937 rng(9583);
  constexpr string_view phrases[]{
      "昨日は駅から川沿いに歩いて自宅に帰りました。",
      "職場で新しい資料を読みました。",
      "山には赤い花が咲き、海では小さな魚が泳いでいた。",
      "吹雪のため列車の到着が遅れています。",
      "新しい住まいの住所を伝えてください。",
      "次の会議は来週の水曜日です。",
      "Αύριο το πρωί θα πάμε στη θάλασσα. ",
      "Маленький город стоит на берегу реки. ",
      "Cette année, les élèves lisent à la bibliothèque. ",
      "Na praça, João vê o ônibus partir. ",
      "우체국은 공원 옆에 있습니다. ",
      "We left before sunrise and walked for miles. ",
      "咖啡馆位于广场附近。",
      "השמש זורחת מעל הים. "};
  constexpr string_view names[]{
      "Kraków", "München", "Нижний",   "Łódź",  "کابل",   "東京",
      "กรุงเทพ", "Δελφοί",  "서울",     "重庆",  "福岡市", "北京",
      "びわこ", "Łukasz",  "Οδυσσέας", "André", "São",    "København"};
  constexpr string_view emojis[]{
      "🐕", "🚉", "👋", "👨‍👦", "👩🏽‍💻", "🚤", "💡", "💻",
      "📖", "🍎", "🌧️", "🇯🇵"};
  auto pick = [&](auto& values) { return values[rng() % std::size(values)]; };
  auto han = [](unsigned cp) {
    string bytes;
    if (cp > 0xffff) bytes += char(240 | cp >> 18);
    bytes += char(cp > 0xffff ? 128 | ((cp >> 12) & 63) : 224 | (cp >> 12));
    bytes += char(128 | ((cp >> 6) & 63));
    bytes += char(128 | (cp & 63));
    return bytes;
  };
  auto full = [&](string_view label, string_view pattern, const string& text,
                  Op op = Op::test) {
    cases.push_back({label, pattern, op, text, {{0, text.size()}}});
  };
  auto late = [&](string_view label, string_view pat, const string& before,
                  const string& match, Op op = Op::search) {
    cases.push_back({label,
                     pat,
                     op,
                     before + match + "!",
                     {{before.size(), before.size() + match.size()}}});
  };
  auto absent = [&](string_view label, string_view pattern, const string& text,
                    Op op = Op::contains) {
    cases.push_back({label, pattern, op, text, {}});
  };
  auto count = [&](string_view label, string_view pattern, const string& text,
                   size_t expected) {
    cases.push_back({label, pattern, Op::count, text, {}, false, expected});
  };
  string prose, greetings, joined, mixed, east, plane2, marks, ids, letters,
      words, digits, logs;
  constexpr string_view numerals[]{"0", "1", "７", "９", "३", "٩",
                                   "๒", "𝟭", "۴",  "፭",  "六"};
  constexpr string_view roots[]{"s", "élève", "Öl", "水", "π",   "день", "성",
                                "म", "月",    "טו", "א",  "عام", "Ⲃ",    "𠮷"};
  for (size_t i = 0; i < 768; ++i) {
    prose += pick(phrases);
    greetings += string(pick(names)) + " " + string(pick(emojis)) + "  ";
    joined += pick(names);
    east += han(0x4e00 + rng() % 20992);
    plane2 += han(0x20000 + rng() % 22000);
    mixed += rng() % 3 == 1 ? han(0x4e00 + rng() % 20992) : string(pick(roots));
    marks += string(pick(roots)) + (rng() % 2 ? "\xcc\x81" : "\xcc\x88");
    for (int j = 0; j < 3; ++j) {
      auto name = pick(roots);
      letters += name;
      words += string(name) + (rng() % 2 ? "," : " ");
      digits += pick(numerals);
    }
    ids += string(pick(names)) + " " + std::to_string(100 + rng() % 900) + ", ";
    logs += "[" + std::to_string(i) + "] " + string(pick(names)) + " /info " +
            string(pick(roots)) + "\n";
  }
  constexpr auto product = R"(\p{L}+-\p{Nd}{4})"sv;
  full("product-cjk", product, east + "-2025");
  full("product-plane2", product, plane2 + "-2025");
  full("product-wide", product, mixed + "-2025");
  full("product-world", product, letters + "-2025");
  absent("product-bad", product, letters + "-202x", Op::test);
  full("marked", R"((?:\p{L}\p{M}*)+)", marks, Op::match);
  full("accented", R"([\p{L}\p{M}]+)", joined, Op::match);
  full("any-number", R"([\p{N}\p{L}]+)", digits);
  full("chat-full", R"([^\n]+\?+)", greetings + "???");
  full("text-full", R"([^\t]+:[ \t]*)", prose + ":  ");
  full("text-prefix", R"(.+)", prose, Op::prefix);
  full("ids-full", R"((?:[\p{L}\p{M}]+ \d{3}, )+)", ids);
  late("prose-code", R"(\p{L}+\p{Nd}{3,})", prose + " ", "番号００１");
  late("prose-label", R"(\p{L}+\p{P}\p{Nd}+)", prose + " ", "記号。１２");
  late("mixed-date", R"(\p{L}{2,5}\s+\p{Nd}{4})", prose + " ", "先月 ２０２５");
  late("prose-signed", R"(\p{Sc}\p{Nd}+[.,]\d+)", prose + " ", "€123,45");
  late("token-symbol", R"(\p{So}{3,})", prose + " ", "🐇🌎🌟");
  late("log-symbol", R"(\p{So}{2,})", logs, "🌟🌟");
  late("emoji-joiner", R"(\p{So}\x{200D}\p{So})", prose, "👨‍👦");
  late("emoji-pair", R"(🇦🇺|🇫🇷|🇬🇷)", greetings, "🇦🇺");
  late("case-greek", R"((?i)κόσμος)", prose, "ΚΌΣΜΟΣ");
  late("case-accent", R"((?i)étiquette)", prose, "ÉTIQUETTE");
  late("case-az", R"((?i)Status=closed)", logs, "status=CLOSED");
  late("case-title", R"((?i)\bMÜNCHEN\b)", prose + " ", "münchen");
  late("keyword-utf8", R"(日時|受信|送信)", prose, "受信");
  late("word-ending", R"(\b\p{L}+市役所\b)", prose + " ", "横浜市役所");
  late("word-mark", R"(\b\p{L}+\p{M}{2,})", prose + " ", "t\xcc\x81\xcc\x88");
  late("text-bracket", R"(【[^】\n]+】)", prose, "【予約】");
  late("ascii-around", R"(\p{L}+::\d+)", logs, "処理::６");
  late("date-field", R"(\p{Nd}+\p{P}\p{Nd}+\p{P}\p{Nd}+)", logs, "３.４.５");
  late("line-key", R"((?m)^注意[^!\n]+)", logs, "注意 報告");
  late("log-tail", R"((?:WARN|ERROR):\s+[^\s!]+)", logs, "ERROR: 台風");
  late("symbol-prefix", R"(\p{So}+\s+\p{Nd}+)", greetings, "🌎 ５");
  absent("name-miss", R"(\b京都\b)", prose);
  absent("chat-miss", R"(\p{L}+[\-_]\d+)", greetings);
  absent("han-miss-id", R"(\p{sc=Han}{2,}\s+\d+)", east);
  count("utf-words", R"(\b\p{L}+\b)", words, 2304);
  count("utf-groups", R"(\p{L}+)", words, 2304);
  count("combining", R"(\p{M}+)", marks, 768);
  count("utf-token", R"([\p{L}\p{M}]+\s+\d{3})", ids, 768);
  count("utf-line", R"((?m)^\[\d+\])", logs, 768);
  count("utf-log", R"(/info \p{L}+)", logs, 768);
  count("utf-blanks", R"(\s+)", ids, 1536);
  count("roots-or-spaces", R"(\p{L}+|[, ])", words, 4608);
  return cases;
}

}  // namespace edges

#pragma once
#include "workloads.hh"

namespace edges {

// Short records, early matches and changing alphabets complement the
// long runs and absent markers in the other corpora. Each offset and
// count follows from the construction, independent of the engines.
inline std::vector<Case> record_cases() {
  std::vector<Case> v;
  auto matched = [&](string_view name, string_view pattern, const string& text,
                     Op op = Op::match, string_view rest = {}) {
    v.push_back({name, pattern, op, text + string(rest), {{0, text.size()}}});
  };
  auto search = [&](string_view name, string_view pattern, const string& head,
                    const string& hit, const string& tail) {
    v.push_back({name,
                 pattern,
                 Op::search,
                 head + hit + tail,
                 {{head.size(), head.size() + hit.size()}}});
  };
  auto missing = [&](string_view name, string_view pattern, const string& text) {
    v.push_back({name, pattern, Op::search, text, {}});
  };
  auto count = [&](string_view name, string_view pattern, const string& text,
                   size_t n) {
    v.push_back({name, pattern, Op::count, text, {}, false, n});
  };
  std::mt19937 rng(3115);
  constexpr string_view words[] = {"mañana", "Привет", "étude", "μελέτη",
                                   "किताब",  "ספר",    "東京",  "ภาษา",
                                   "서울",   "Łódź"};
  constexpr string_view terms[] = {"赤", "猫", "東京", "水",   "学校", "試験",
                                   "川", "海", "技術", "帰宅", "返信", "𠮷野"};
  constexpr string_view amounts[] = {"８９０", "501",  "८१",  "٩٧",
                                     "3",      "２８", "۲۵۴", "０８"};
  auto pick = [&](auto& options) {
    return string(options[rng() % std::size(options)]);
  };
  string entries, plain, list, docs, names, code;
  for (unsigned i = 0; i < 384; ++i) {
    auto word = pick(words), term = pick(terms), amount = pick(amounts);
    entries += term + ": " + amount + " µs\n";
    plain += word + " " + term + "; ";
    list += word + ":" + term + " | ";
    docs += term + (rng() % 2 ? "で。" : "は、");
    names += word + " ";
    code += "a=" + std::to_string(rng() % 9000) + ", ";
  }
  constexpr auto kana = R"([\p{sc=Hiragana}\p{sc=Katakana}]+-[0-9]{4})"sv;
  constexpr auto readings = R"(\p{sc=Han}+\p{sc=Hiragana}{2,})"sv;
  constexpr auto number = R"(\p{L}+:\s+\p{N}+(?:\.\p{N}+)?)"sv;
  constexpr auto period = R"(\p{L}{3,8}\s+\p{N}{2,4})"sv;
  matched("kana-prefix-short", kana, "むらサキ-1910", Op::prefix, "後");
  matched("decimal-tiny", number, "X: 4");
  matched("decimal-fraction", number, "Διάρκεια:  १.２");
  matched("arabic-number", number, "زمن: ١٠٢.٣", Op::prefix, entries);
  matched("devanagari-mark", R"([\p{L}\p{M}]+:\s+\d+)", "मात्रा: १५");
  matched("street-number", R"(\p{sc=Han}{1,5}\d+丁目\d+番地)",
          "赤羽台２丁目１２番地");
  matched("prefix-bracket", R"(\[\p{L}+\]\s+\d+)", "[速報] ९८", Op::prefix,
          plain);
  matched("prefix-literal", R"(受付:\s+\p{L}+\s+\d{3})", "受付: Berlin ５０６",
          Op::prefix, list);
  matched("mixed-mark-test", R"([\p{L}\p{M} ]+)", names, Op::test);
  matched("cjk-run-test", R"((?:\p{sc=Han}+[では][。、])+)", docs, Op::test);
  search("word-first", readings, "", "走った", "。" + docs);
  search("word-early", readings, "昨日は、", "出会いが", "。" + docs);
  search("word-next", readings, docs + "-", "走った", "!");
  search("number-first", period, "", "Año １５", "; " + plain);
  search("number-mid", period, plain.substr(0, plain.find(';') + 1),
         "Αθήνα ９５", "; " + plain);
  search("number-next", period, plain, "Berlin 1988", ".");
  search("mixed-case-early", R"((?i)\bCAFÉ\b)", " ", "café", " / " + names);
  search("mixed-case-late", R"((?i)ΣΊΓΜΑ)", names, "σίγμα", ".");
  search("punct-notice", R"(\p{L}{2,}[#@]\p{Nd}+)", "注釈 " + plain, "先生#４",
         ".");
  search("ip-units", R"(\p{Nd}+[.,]\p{Nd}+\s+μs)", entries, "４,５６ μs", ".");
  search("utf-delimited", R"(「[^」\n]+」)", plain, "「質問があります」", "。");
  missing("absent-kind", R"(\p{sc=Han}+\d{4})", docs);
  missing("absent-suffix", R"(\p{L}+\s+終了)", plain);
  missing("currency-miss", R"(\p{Sc}\s*\p{Nd}+(?:\.\p{Nd}{2})?)", entries);
  count("entries", R"(\pL+:\s+\p{Nd}+)", entries, 384);
  count("bracket-lines", R"((?m)^\p{sc=Han}+:\s+\pN+\s+µs$)", entries, 384);
  count("entries-units", R"(\p{Nd}+\s+µs)", entries, 384);
  count("words-hyphen", R"([\pL\pM]+:\p{sc=Han}+)", list, 384);
  count("mixed-runs", R"([\pL\pM]+)", plain, 768);
  count("short-integers", R"([a-z]+=\d+)", code, 384);
  for (bool bytes : {false, true}) {
    constexpr auto tags = R"((item|items)(.*?)(;|!))"sv;
    auto text = "items_" + code + ";" + plain;
    auto k = text.find(';');
    v.push_back({"middle-lazy",
                 tags,
                 Op::search,
                 text,
                 {{0, k + 1}, {0, 4}, {4, k}, {k, k + 1}},
                 bytes});
    auto line = "PUT " + code + " 201 CREATED";
    auto n = line.size();
    v.push_back({"middle-tags",
                 R"(^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$)",
                 Op::match,
                 line,
                 {{0, n}, {0, 3}, {n - 11, n - 8}, {n - 7, n}},
                 bytes});
    auto unit = "aB3_c"s;
    auto input = ">" + repeat(unit, 127) + ".";
    v.push_back({"period-offset",
                 R"(>((aB3_c)+)+\.)",
                 Op::match,
                 input,
                 {{0, input.size()},
                  {1, input.size() - 1},
                  {input.size() - 6, input.size() - 1}},
                 bytes});
  }
  return v;
}

}  // namespace edges

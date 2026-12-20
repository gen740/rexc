#pragma once
#include "workloads.hh"

namespace edges {

// A separate distribution check. The same fields move between lines,
// alternate scripts, repeat, or fail only near the end. Expected offsets
// refer to construction boundaries, without querying a regex engine.
inline std::vector<Case> mixed_cases() {
  std::vector<Case> cases;
  std::mt19937 random(75891);
  constexpr string_view names[] = {"桜",    "𠮷田",  "Λίμα", "Åke", "河川",
                                   "Париж", "Nîmes", "Łódź", "عمان"};
  constexpr string_view nums[] = {"０９", "٢٨", "७२", "11", "𝟠𝟛"};
  constexpr string_view marks[] = {"é", "a", "ñ", "日", "Ç", "ω", "𠮷"};
  auto pick = [&](const auto& values) {
    return string(values[random() % std::size(values)]);
  };
  string plain, labels, list, clusters, lines, refs, comments;
  for (unsigned i = 0; i < 173; ++i) {
    auto a = pick(names), n = pick(nums);
    plain += a + "." + n + " ";
    labels += a + "-" + n + ";";
    list += (random() % 2 ? "町で。" : "𠮷田は、");
    clusters += pick(marks);
    lines += a + ": " + (i % 3 == 0 ? "\n" : "") + n +
             (i % 5 == 0 ? " kg!\n" : " kg\n");
    refs += "(" + a + ") " + n + " / ";
    comments += " / " + a + "=" + n;
  }
  auto test = [&](string_view name, string_view pattern, const string& text,
                  bool valid) {
    cases.push_back({name, pattern, Op::test, text, {}});
    if (valid) cases.back().groups.push_back({0, text.size()});
  };
  auto find = [&](string_view name, string_view pattern, const string& head,
                  const string& hit, const string& rest) {
    cases.push_back({name,
                     pattern,
                     Op::search,
                     head + hit + rest,
                     {{head.size(), head.size() + hit.size()}}});
  };
  auto count = [&](string_view name, string_view pattern, const string& text,
                   size_t n) {
    cases.push_back({name, pattern, Op::count, text, {}, false, n});
  };

  constexpr auto tag = R"((?:\pL+-\p{Nd}{2};)+)"sv;
  test("fields", tag, labels, true);
  test("fields-bad-tail", tag, labels + "出口-０;", false);
  test("alternating-marks", R"((?:\pL\pM*)+)", clusters, true);
  test("mark-at-start", R"((?:\pL\pM*)+)", "́" + clusters, false);
  test("punctuation-tail", R"((?:\p{sc=Han}+[でには][。、])+)", list + "港は!",
       false);
  test("mixed-windows", R"((?:\pL{1,12}\.\d{2} )+)", plain, true);

  find("cjk-mid", R"(\p{sc=Han}+\p{sc=Hiragana}{2,})",
       list.substr(0, list.find("、") + 3) + "。", "川だった", list);
  find("cjk-late", R"(\p{sc=Han}+\p{sc=Hiragana}{2,})", list, "海にある", "。");
  find("decomposed", R"(\pL\pM+)", plain, "á́", "b");
  find("folded-greek", R"((?i)\bΘΈΜΑ\b)", comments + " ", "θέμα", " / " + plain);
  find("money", R"(\p{Sc}\s*\d+(?:\.\d{2})?)", comments, "€ １８.４０", "/unit");
  find("pair-separator", R"(\pL{2,8}\s+\p{Nd}{2,4})", refs, "大阪 ١٠", ":");
  count("field-count", R"(\pL+-\d\d;)", labels, 173);
  count("base-count", R"(\pL\pM*)", clusters, 173);
  count("wrap-count", R"((?m)^\pL+:\s+\d+\s+kg$)", lines, 138);
  count("bracket-count", R"(\(\pL+\)\s+\pN+)", refs, 173);

  auto short_id = string("あいウ-４９３２");
  cases.push_back({"leading-id",
                   R"([\p{sc=Hiragana}\p{sc=Katakana}]+-\d{4})",
                   Op::prefix,
                   short_id + plain,
                   {{0, short_id.size()}}});
  cases.push_back({"leading-partial",
                   R"([\p{sc=Hiragana}\p{sc=Katakana}]+-\d{4})",
                   Op::prefix,
                   "あいウ-４９" + plain,
                   {}});
  auto msg = "機器" + comments + " 503 ERROR";
  cases.push_back({"last-fields",
                   R"(^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$)",
                   Op::match,
                   msg,
                   {{0, msg.size()},
                    {0, 6},
                    {msg.size() - 9, msg.size() - 6},
                    {msg.size() - 5, msg.size()}}});
  cases.push_back({"last-fields-miss",
                   R"(^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$)",
                   Op::match,
                   msg + "!",
                   {}});
  for (bool bytes : {false, true}) {
    auto middle = repeat("one/x-e;", 119);
    auto full = "get" + middle + "end";
    cases.push_back({"overlapping-markers",
                     R"((get|getone)(.*)(end|done))",
                     Op::search,
                     full + "!",
                     {{0, full.size()},
                      {0, 3},
                      {3, full.size() - 3},
                      {full.size() - 3, full.size()}},
                     bytes});
    auto body = repeat("aB09_", 133);
    auto text = "hdr=" + body + "!";
    cases.push_back({"repeated-tail",
                     R"(^hdr=((aB09_)+)!$)",
                     Op::match,
                     text,
                     {{0, text.size()},
                      {4, 4 + body.size()},
                      {text.size() - 6, text.size() - 1}},
                     bytes});
  }
  return cases;
}

}  // namespace edges

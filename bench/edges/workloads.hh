#pragma once
#include <cstddef>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace edges {

using namespace std::literals;
using std::size_t;
using std::string;
using std::string_view;

enum class Op { test, match, prefix, search, count, contains };

struct Span {
  size_t start, end;
  bool operator==(const Span&) const = default;
};

struct Case {
  string_view name, pattern;
  Op op;
  string text;
  std::vector<Span> groups;
  bool bytes = false;
  size_t count = 0;
};

inline string repeat(string_view unit, size_t n) {
  string s;
  s.reserve(n * unit.size());
  while (n--) s += unit;
  return s;
}

// All offsets are byte offsets into the original subject. Empty groups
// mean no match. Count cases supply a separate non-overlapping total.
inline std::vector<Case> cases() {
  constexpr auto kana = R"([\p{sc=Hiragana}\p{sc=Katakana}]+-[0-9]{4})"sv;
  constexpr auto decimal = R"(\p{L}+:\s+\p{N}+(?:\.\p{N}+)?)"sv;
  constexpr auto script = R"(\p{sc=Han}+\p{sc=Hiragana}{2,})"sv;
  constexpr auto bound = R"(\p{L}{3,8}\s+\p{N}{2,4})"sv;
  constexpr auto log = R"(^(\S+)\s+(?:.*\s)?(\d+)\s+(\w+)$)"sv;
  constexpr auto overlap = "(foo|foobar)(.*)(baz|qux)"sv;
  std::vector<Case> v;
  auto word = repeat("かなカナ", 1024);
  auto key = word + "-1234";
  auto value = "重量:　１２３.４５"s;
  auto kana_prefix = "あイうエ-2026"s;
  v.push_back(
      {"kana-short", kana, Op::match, kana_prefix, {{0, kana_prefix.size()}}});
  v.push_back({"kana-full", kana, Op::match, key, {{0, key.size()}}});
  v.push_back({"kana-test", kana, Op::test, key, {{0, key.size()}}});
  v.push_back({"kana-miss", kana, Op::test, word + "-123x", {}});
  v.push_back({"kana-prefix", kana, Op::prefix, key + "!", {{0, key.size()}}});
  v.push_back({"decimal-short", decimal, Op::match, value, {{0, value.size()}}});
  value = repeat("Δι", 2048) + ":  １２３.４５";
  v.push_back({"decimal-full", decimal, Op::match, value, {{0, value.size()}}});
  v.push_back(
      {"decimal-prefix", decimal, Op::prefix, value + "!", {{0, value.size()}}});
  v.push_back({"decimal-miss", decimal, Op::match, value + ".", {}});
  auto pre = repeat("東京と、大阪へ。", 2048);
  auto ok = "読んだ"s;
  v.push_back({"han-late",
               script,
               Op::search,
               pre + ok,
               {{pre.size(), pre.size() + ok.size()}}});
  v.push_back({"han-miss", script, Op::search, pre, {}});
  v.push_back({"han-count",
               script,
               Op::count,
               repeat("読んだ。聞いた。猫。", 2048),
               {},
               false,
               4096});
  pre = repeat("abcdefghi: 9 ឆឆ ९८ ", 2048);
  ok = "山田君 １２３";
  v.push_back({"bound-late",
               bound,
               Op::search,
               pre + ok,
               {{pre.size(), pre.size() + ok.size()}}});
  v.push_back({"bound-miss", bound, Op::search, pre, {}});
  v.push_back({"bound-count",
               bound,
               Op::count,
               repeat("abc 12, Αθήνα 9999. ", 2048),
               {},
               false,
               4096});
  for (bool bytes : {false, true}) {
    auto line = "GET " + repeat("item ", 512) + "403 DENIED";
    auto n = line.size();
    v.push_back({"log",
                 log,
                 Op::match,
                 line,
                 {{0, n}, {0, 3}, {n - 10, n - 7}, {n - 6, n}},
                 bytes});
    v.push_back({"log-miss", log, Op::match, line + "!", {}, bytes});
    auto text = "foobar" + repeat("baz_foo_", 1024) + "qux";
    n = text.size();
    v.push_back({"overlap",
                 overlap,
                 Op::search,
                 text,
                 {{0, n}, {0, 3}, {3, n - 3}, {n - 3, n}},
                 bytes});
    v.push_back({"overlap-miss",
                 overlap,
                 Op::search,
                 "foobar" + string(4096, 'x'),
                 {},
                 bytes});
  }
  auto tail = string(65536, 'a') + "b";
  v.push_back(
      {"run-start", "(?:a+)+b", Op::test, tail, {{0, tail.size()}}, true});
  v.push_back({"run-middle",
               "x(?:a+)+b",
               Op::test,
               "x" + tail,
               {{0, tail.size() + 1}},
               true});
  v.push_back({"run-late",
               ".*(?:a+)+b",
               Op::test,
               "xyz" + string(117, 'q') + tail,
               {{0, 120 + tail.size()}},
               true});
  for (auto unit : {"ab"sv, "abc"sv, "abcd"sv, "abcde"sv}) {
    auto text = repeat(unit, 65536 / unit.size());
    auto n = text.size();
    auto pattern = unit.size() == 2   ? "((ab)+)+!"sv
                   : unit.size() == 3 ? "((abc)+)+!"sv
                   : unit.size() == 4 ? "((abcd)+)+!"sv
                                      : "((abcde)+)+!"sv;
    v.push_back({unit,
                 pattern,
                 Op::match,
                 text + "!",
                 {{0, n + 1}, {0, n}, {n - unit.size(), n}},
                 true});
  }
  // Nonperiodic counterparts make it possible to separate symbol
  // classification and capture costs from skipping repeated input.
  std::mt19937 rng(419);
  auto mix = [&](size_t n, std::initializer_list<string_view> parts) {
    string text;
    while (n--) text += parts.begin()[rng() % parts.size()];
    return text;
  };
  auto varied = mix(4096, {"あ", "カ", "ん", "ミ", "ぬ", "ね", "ア", "な", "ぶ",
                           "い", "ゾ", "サ", "ふ", "ギ"}) +
                "-9543";
  v.push_back({"kana-varied", kana, Op::match, varied, {{0, varied.size()}}});
  varied = mix(4096, {"a", "Ж", "π", "あ", "日", "ú", "م", "अ", "Ω", "𐐀"}) +
           ": ١٣٤.２";
  v.push_back({"decimal-varied",
               decimal,
               Op::prefix,
               varied + "!",
               {{0, varied.size()}}});
  varied = mix(2048, {"晴れ。", "東京の、", "大阪へ。", "１２３", "水。",
                      "晴れ!", "本を、", "川に。", "🌊"});
  v.push_back({"han-varied",
               script,
               Op::search,
               varied + "走った",
               {{varied.size(), varied.size() + 9}}});
  varied = mix(4096, {"go 12345.", "HELLO 1.", "12.3.4 ", "...abc,",
                      "午前 3時。", "αβ1", "\n", "a b c "});
  v.push_back({"bound-varied",
               bound,
               Op::search,
               varied + ";London 55",
               {{varied.size() + 1, varied.size() + 10}}});
  for (bool bytes : {false, true}) {
    auto row = "POST " +
               mix(512, {"ERR ", "200 ", "/api ", "2346: ", "0.15 ", "- "}) +
               "202 OK";
    auto n = row.size();
    v.push_back({"log-varied",
                 log,
                 Op::match,
                 row,
                 {{0, n}, {0, 4}, {n - 6, n - 3}, {n - 2, n}},
                 bytes});
    auto src = "foo" +
               mix(2048, {"bar_", "baz_", "foo_", "qux_", "b", "z", "."}) +
               "baz";
    n = src.size();
    v.push_back({"overlap-varied",
                 overlap,
                 Op::search,
                 src,
                 {{0, n}, {0, 3}, {3, n - 3}, {n - 3, n}},
                 bytes});
    auto late = "foobar" + mix(48, {"ab", "cd", "xy", "z"}) + "baz";
    auto end = late.size();
    late += mix(2048, {"abc", "foo", "xy", "B", "l"});
    v.push_back({"overlap-earlier",
                 overlap,
                 Op::search,
                 late,
                 {{0, end}, {0, 3}, {3, end - 3}, {end - 3, end}},
                 bytes});
  }
  return v;
}

}  // namespace edges

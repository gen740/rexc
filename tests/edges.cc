#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <random>
#include <rexc/rexc.hh>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../bench/edges/corpora.hh"

namespace {

using namespace rexc::detail;
namespace scalar = rexc::unicode::impl;
using namespace std::literals;

template <class Re>
void fixture(const Re& re, const edges::Case& c) {
  using edges::Op;
  auto s = View(c.text);
  if (c.op == Op::contains) {
    assert(re.contains(s) == !c.groups.empty());
    assert(bool(re.search(s)) == re.contains(s));
    return;
  }
  if (c.op == Op::test) {
    assert(re.test(s) == !c.groups.empty());
    assert(bool(re.match(s)) == re.test(s));
    return;
  }
  if (c.op == Op::count) {
    size_t n = 0;
    for (auto m : re.find_all(s)) {
      assert(!m.view().empty());
      ++n;
    }
    assert(n == c.count && re.find_all(s).count() == n);
    return;
  }
  auto m = c.op == Op::match    ? re.match(s)
           : c.op == Op::prefix ? re.prefix(s)
                                : re.search(s);
  assert(bool(m) == !c.groups.empty());
  if (c.op == Op::match) assert(bool(m) == re.test(s));
  if (c.op == Op::search) assert(bool(m) == re.contains(s));
  if (m) assert(c.groups.size() == 1 + re.capture_count());
  for (size_t i = 0; i < c.groups.size(); ++i) {
    auto [first, last] = c.groups[i];
    assert(m[i] && m[i]->data() == s.data() + first &&
           m[i]->size() == last - first);
  }
}

void fixtures(const std::vector<edges::Case>& cases) {
  for (const auto& c : cases) {
    auto check = [&](auto result) {
      assert(result);
      fixture(*result, c);
      fixture(*result, c);
    };
    if (c.bytes) {
      check(rexc::bytes::compile(c.pattern));
      check(rexc::bytes::compile(c.pattern, rexc::no_jit));
    } else {
      check(rexc::compile(c.pattern));
      check(rexc::compile(c.pattern, rexc::no_jit));
    }
  }
}

size_t comparisons = 0;

void compare(View pattern, std::mt19937& random, bool generated = false) {
  Compiler c{pattern, true};
  scalar::Alphabet alphabet;
  c.parse(&alphabet);
  const auto& p = c.p;
  auto result = rexc::compile(pattern);
  assert(result);
  DeferredRows<scalar::ScalarRows> cache;
  std::vector<size_t> scratch;
  auto check = [&](View text, Mode mode, size_t offset) {
    auto pos =
        mode == Mode::search ? rexc::utf8::impl::boundary(text, offset) : 0;
    Capture expected[inline_slots]{}, actual[inline_slots]{};
    LargePlan::threads(p, text, mode, pos, expected, scratch,
                       scalar::Cursor{alphabet});
    auto m = mode == Mode::full     ? result->match(text)
             : mode == Mode::prefix ? result->prefix(text)
                                    : result->search(text, offset);
    bool cached = cache.run(p, text, mode, pos, actual, alphabet);
    for (size_t i = 0; i < p.names.size(); ++i) {
      auto equal = [&](auto a, auto b) {
        return a == b && (!a || a->data() == b->data());
      };
      if (!equal(expected[i], m[i]) ||
          (cached && !equal(expected[i], actual[i]))) {
        std::cerr << "mismatch " << pattern << " on " << text << " mode "
                  << int(mode) << " at " << offset << " group " << i << "\n";
        std::abort();
      }
    }
    if (mode == Mode::full) assert(result->test(text) == bool(expected[0]));
    if (mode == Mode::search && !offset) {
      assert(result->contains(text) == bool(expected[0]));
      if (generated && p.min_bytes) {
        size_t total = 0;
        for (size_t at = 0;;) {
          Capture found[inline_slots]{};
          LargePlan::threads(p, text, Mode::search, at, found, scratch,
                             scalar::Cursor{alphabet});
          if (!found[0]) break;
          assert(!found[0]->empty());
          at = match_end(text, *found[0]);
          ++total;
        }
        assert(total == result->find_all(text).count());
      }
    }
    ++comparisons;
  };
  if (generated) {
    constexpr View atoms[] = {
        "a", "b",  "漢",    "Ω",         "ω",    "字",       "あ",       "１",
        "ä", "β",  "9",     "😽",        "🍂",   ":",        "-",        ".",
        " ", "\n", "A",     "x",         "0",    "あ",       "い",       "2",
        "a", "_",  "$\xFF", "x\xF0\x90", "\xFF", "\xC0\xBF", "\xEF\xBC", "Ж",
        "ж", "𠮷", "a:２",  "漢字3",     "x",    "a",        " ",        "\0"sv};
    for (int i = 0; i < 24; i++) {
      std::string s;
      unsigned n = i < 20 ? random() % 37 : 300 + random() % 250;
      if (i > 21) {
        std::string unit;
        for (size_t j = 0; j < 1 + random() % 12; j++)
          unit += atoms[random() % std::size(atoms)];
        while (s.size() < n) s += unit;
        if (random() % 2)
          s += "a";
        else
          s.insert(s.size() / 2, "_");
      } else
        for (size_t l = 0; l < n; l++) s += atoms[random() % std::size(atoms)];
      for (auto mode : {Mode::search, Mode::prefix, Mode::full})
        check(s, mode, 0);
      check(s, Mode::search, random() % (s.size() + 1));
    }
    return;
  }
  constexpr View atoms[] = {"a",
                            "b",
                            "a",
                            "a",
                            "b",
                            "!",
                            "0",
                            " ",
                            "\n",
                            "北",
                            "え",
                            "カ",
                            "β",
                            "१",
                            "😺",
                            "\0"sv,
                            "\xff",
                            "\x80",
                            "\xed\xa0\x80",
                            "\xf0\x90"};
  for (unsigned trial = 0; trial < 128; trial++) {
    std::string s;
    if (trial < 32)
      s = std::string(trial, 'a') + "b";
    else
      for (size_t i = 0, n = random() % 25; i < n; ++i)
        s += atoms[random() % std::size(atoms)];
    check(s, Mode::full, 0);
    check(s, Mode::prefix, 0);
    for (size_t i = 0; i <= s.size(); ++i) check(s, Mode::search, i);
  }

  // A greedy loop can have its last viable exit hundreds of bytes before
  // the end. A failed speculative suffix must restore the original winner.
  for (View prefix : {"a", "aa", "ab", "foo", "foobar", "xxfoo", "北"}) {
    std::string text(prefix);
    for (size_t i = 0; i < 1100; i++) text += char('j' + random() % 9);
    for (auto tail :
         {"", "!", "a", "b", "qux", "ba\nab", "baz\xff", "baz\nfooqux", "あ"}) {
      auto input = text + tail;
      for (auto mode : {Mode::full, Mode::prefix, Mode::search})
        check(input, mode, 0);
      check(input, Mode::search, 1);
    }
    text.insert(115, "baz");
    check(text, Mode::prefix, 0);
    check(text, Mode::search, 0);
  }
  // Vary the alignment of the required scalar across every SIMD lane
  // and the boundary between the scalar tail and the next full block.
  for (size_t i = 0; i < 36; ++i) {
    std::string text;
    for (size_t j = 0; j < 559 + i; ++j) text += char('k' + random() % 8);
    for (auto tail : {"草の、読んだ", "𠮷歩いた。", "abc ３𐒠", "$１", "水!９",
                      "a\xed\xa0\x80"
                      "abc ７８",
                      "aa😺😺", "a!a\nb", "北え"}) {
      auto s = text + tail;
      check(s, Mode::search, 0);
      check(s, Mode::search, 1);
    }
    std::string line = "key=123;" + text;
    for (auto suffix :
         {"", "!", "!\n", ";\nkey=z😀", "baz!", "bazx", "北", "\xff"}) {
      auto s = line + suffix;
      check(s, Mode::search, 0);
      check(s, Mode::prefix, 0);
    }
  }
}

// Vary branch priority, captures, UTF-8 validity and run alignment
// together. Keep the grammar within the number of oracle capture slots.
void sweep(unsigned seed, int rounds) {
  std::mt19937 rng(seed);
  auto pick = [&](auto&& list) { return list[rng() % std::size(list)]; };
  constexpr View pieces[] = {"a",       "b",
                             "x",       "0",
                             " ",       "\\s",
                             "\\pL",    "\\P{L}",
                             "\\pN",    "\\w",
                             "\\d",     "\\p{Han}",
                             "_",       "[漢a]",
                             "[ab]",    "[a-z]",
                             "[.-]",    "[aA]",
                             "[^:]",    "[^\\n]",
                             "[１-９]", "\\p{Hiragana}",
                             "\\p{Sc}", "🍂",
                             "[界🍂]",  "\\W",
                             ".",       "[あいう]",
                             "(?i:Ω)",  "\\p{M}",
                             "[^0-9]",  "[.:]",
                             "ä",       "[\\x00-\\x7f]",
                             "[Жж]"};
  constexpr View quant[] = {"",      "+",     "*",    "?",  "{2}",
                            "{1,3}", "{0,3}", "{2,}", "+?", "*?",
                            "??",    "",      "",     "+",  ""};
  constexpr View scope[] = {"^", "(?m)^", "\\b", "(?i)", "", "",
                            "",  "",      "",    "",     ""};
  constexpr View end[] = {"$", "\\b", "(?m)$", "", "", "", "", "", "", ""};
  for (int f = 0; f < rounds; f++) {
    std::string pattern(pick(scope));
    int num = 1 + rng() % 6;
    for (int k = 0; k < num; k++) {
      std::string atom(pick(pieces));
      if (rng() % 7 == 0)
        atom = "(?:" + atom + "|" + std::string(pick(pieces)) + ")";
      atom += pick(quant);
      if (rng() % 5 == 0) atom = "(" + atom + ")";
      pattern += atom;
      if (rng() % 10 == 0 && k + 1 < num) pattern += "|";
    }
    pattern += pick(end);
    compare(pattern, rng, true);
  }
}

void scalar_columns(std::mt19937& random) {
  Compiler c{R"((\p{L}+)(\p{Any}|\d+))", true};
  scalar::Alphabet alphabet;
  c.parse(&alphabet);
  scalar::ScalarRows rows(c.p);
  assert(rows.build(c.p, alphabet));
  auto verify = [&](View text) {
    size_t pos = 0, end = 0;
    int cp = rexc::utf8::impl::scalar(text, end);
    unsigned col = rows.next(text, pos);
    assert(pos == (cp < 0 ? 1 : end));
    assert(col == (cp < 0 ? 1 : rows.lookup(cp)));
    if (cp >= 0) {
      std::uint64_t mask = 0;
      for (size_t i = 1; i < c.p.code.size(); ++i) {
        auto n = c.p.code[i];
        if (n.op == Op::byte && alphabet.sets[n.a].has(cp))
          mask |= std::uint64_t{1} << i;
      }
      assert(col == rows.column(mask));
    }
  };
  const auto words = scalar::property(scalar::lookup_property("word"));
  for (int cp = 0; cp <= 0x10ffff; ++cp) {
    assert(scalar::word(cp) == scalar::contains(words, cp));
    assert(scalar::ScalarWords::member(cp) == scalar::word(cp));
    if (cp >= 0xd800 && cp <= 0xdfff) continue;
    char bytes[4]{};
    int len = int(rexc::utf8::impl::width(cp)), v = cp;
    for (int i = len - 1; i > 0; --i) {
      bytes[i] = char(128 | (v & 63));
      v >>= 6;
    }
    bytes[0] = char((len == 1 ? 0 : 256 - (256 >> len)) | v);
    verify(View(bytes, 4));
  }
  for (size_t i = 0; i < 65536; ++i) {
    char bytes[4];
    for (auto& b : bytes) b = char(random());
    for (unsigned n = 1; n <= 4; ++n) verify(View(bytes, n));
  }
}

// A skipped scalar must be well formed, in the same column and wholly
// inside the input. Cover each possible byte substitution, including the
// width changes and surrogate gap at the edges of UTF-8 pages.
void scalar_blocks() {
  Compiler c{R"((\pL+)(\pN+|.))", true};
  scalar::Alphabet alphabet;
  c.parse(&alphabet);
  scalar::ScalarRows rows(c.p);
  assert(rows.build(c.p, alphabet));
  for (View unit :
       {"β", "é", "Ж", "あ", "学", "한", "힣", "𠮷", "९", "𝟭", "😺", "\xc2\x80",
        "\xdf\xbf", "\xe0\xa0\x80", "\xed\x9f\xbf", "\xee\x80\x80",
        "\xef\xbf\xbf", "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf"}) {
    size_t first = 0;
    int cp = rexc::utf8::impl::scalar(unit, first);
    unsigned col = rows.lookup(cp);
    scalar::ScalarBlock block(rows, col, cp);
    std::string s = edges::repeat(unit, 36);
    auto check = [&](View view) {
      auto end = block.skip(view, 0);
      assert(end <= view.size() && end % unit.size() == 0);
      size_t i = 0;
      while (i < end) {
        size_t before = i;
        int value = rexc::utf8::impl::scalar(view, i);
        assert(value >= 0 && i - before == unit.size());
        assert(rows.lookup(value) == col);
      }
      ++comparisons;
    };
    assert(block.skip(s, 0) >= unit.size() * 16);
    for (size_t i = 0; i <= s.size(); ++i) check(View(s).substr(0, i));
    for (size_t i = 0; i < 16 * unit.size(); ++i) {
      auto before = s[i];
      for (int byte = 0; byte < 256; ++byte) {
        s[i] = char(byte);
        check(s);
      }
      s[i] = before;
    }
  }
}

// Each successful block is a concatenation of accepted scalars, including
// across vector boundaries. Different encodings can end in the same byte.
void scalar_alphabets(std::mt19937& random) {
  constexpr View sets[] = {"BδЯ読강𠮷इש", "34７９३٩๒𝟭", "δωЖ", "aβあ😺", "𠮷"};
  for (View s : sets) {
    unsigned char ascii[128]{};
    for (unsigned char c : s)
      if (c < 128) ascii[c] = 1;
    scalar::ScalarAlphabet trie(ascii, 1);
    std::vector<View> allowed;
    for (size_t at = 0; at < s.size();) {
      auto start = at;
      int cp = rexc::utf8::impl::scalar(s, at);
      assert(cp >= 0);
      allowed.push_back(s.substr(start, at - start));
      if (cp >= 128)
        assert(trie.add(reinterpret_cast<const unsigned char*>(s.data() + start),
                        at - start));
    }
    auto check = [&](View text, size_t from) {
      auto end = trie.skip(text, from);
      assert(from <= end && end <= text.size());
      size_t i = from;
      while (i < end) {
        size_t start = i;
        assert(rexc::utf8::impl::scalar(text, i) >= 0 && i <= end);
        auto cp = text.substr(start, i - start);
        assert(std::find(allowed.begin(), allowed.end(), cp) != allowed.end());
      }
      ++comparisons;
    };
    auto data = edges::repeat(s, 48);
    assert(trie.skip(data, 0) > data.size() - 20);
    for (size_t i = 0; i < 128; ++i) check(View(data).substr(0, i), 0);
    for (size_t i = 0; i < 32; ++i) {
      auto saved = data[i];
      for (int byte = 0; byte < 256; ++byte) {
        data[i] = char(byte);
        check(View(data).substr(0, 64), 0);
      }
      data[i] = saved;
    }
    for (int i = 0; i < 256; ++i) {
      auto text = data;
      text[random() % text.size()] = char(random());
      check(text, random() % 32);
    }
  }
  // After merging two singleton tails, a new suffix cannot be shared.
  unsigned char ascii[128]{};
  scalar::ScalarAlphabet trie(ascii, 1);
  auto add = [&](View cp) {
    return trie.add(reinterpret_cast<const unsigned char*>(cp.data()),
                    cp.size());
  };
  assert(add("é") && add("Ω") && !add("ê"));
}

void utf8_blocks(std::mt19937& random) {
  scalar::Utf8Run run;
  run.reject.set('\t');
  run.reject.set('!');
  auto check = [&](View text, size_t pos) {
    auto end = run.skip(text, pos);
    assert(end >= pos && end <= text.size());
    while (pos < end) {
      int cp = rexc::utf8::impl::scalar(text, pos);
      assert(cp >= 0 && cp != '\t' && cp != '!' && pos <= end);
    }
    ++comparisons;
  };
  constexpr View pieces[] = {
      "a北β👋",
      "😀",
      "古池や蛙飛びこむ水の音。",
      "\xe0\xa0\x80\xed\x9f\xbf\xf0\x90\x80\x80\xf4\x8f\xbf\xbf",
      "1234abcd",
      "🌎どこか遠くの町へ向かう。"};
  for (auto piece : pieces) {
    std::string s = edges::repeat(piece, 64);
    for (size_t i = 0; i < 96; ++i) {
      check(View(s).substr(0, i), 0);
      char old = s[i];
      for (int byte = 0; byte < 256; ++byte) {
        s[i] = char(byte);
        check(View(s).substr(0, 128), 0);
      }
      s[i] = old;
    }
    for (int trial = 0; trial < 250; ++trial) {
      auto buf = s;
      for (int j = 0; j < 3; ++j) buf[random() % buf.size()] = char(random());
      check(buf, random() % 64);
    }
  }
}

void scanner_boundaries(std::mt19937& random) {
  for (View pattern : {R"(\b\pL+\b)",
                       R"(\b\p{Han}{8,}\b)",
                       R"(\b\p{Nd}+\b)",
                       R"(\b\p{M}+\b)",
                       R"(\b\p{N}+\b)",
                       R"(\p{So}{2,})",
                       R"(\p{So}{3,})",
                       R"(\p{Sc}+)",
                       R"(\p{L}+)",
                       R"((?m)^\[\d+\])",
                       R"((?m)^a\p{L}+)",
                       R"(/a \pL+)",
                       R"(a\pL+b)",
                       R"(a\pL+!)",
                       R"(\b\p{L}+市役所\b)",
                       R"(\p{So}\x{200D}\p{So})",
                       R"((?i)Status=closed)",
                       R"((?i)κόσμος)",
                       R"((WARN|ERROR):\s+\pL+)",
                       R"(\p{Nd}+\p{P}\p{Nd}+\p{P}\p{Nd}+)"}) {
    Compiler c{pattern, true};
    scalar::Alphabet a;
    c.parse(&a);
    auto re = rexc::compile(pattern);
    assert(re);
    std::vector<size_t> scratch;
    constexpr View pieces[] = {"𠮷",
                               "🌎",
                               "👋",
                               "🌎",
                               "水",
                               "語",
                               "東京市役所",
                               "あ",
                               "A",
                               "a",
                               "bbb",
                               "class",
                               "ᚁ",
                               "π",
                               "１",
                               "٤",
                               "²",
                               "3.3.3",
                               "$",
                               "€",
                               "́",
                               "\n",
                               " \t",
                               "_",
                               "人間万事塞翁之馬",
                               "a語!",
                               "[１２]",
                               "音\n[2]",
                               "/a 日々",
                               "/a word",
                               "👨‍👦",
                               "ERROR: λ",
                               "ſtatuſ=CLOSED",
                               "κόΣΜΟς",
                               "ϰόσμος",
                               "[123]",
                               "/a ",
                               "\0"sv,
                               "\xff",
                               "\xe2\x80"};
    for (size_t t = 0; t < 40; ++t) {
      std::string s = t % 2 ? "\n[1]/a xyz\n" : "";
      for (size_t j = 0; j < 132 + t; ++j)
        s += pieces[random() % std::size(pieces)];
      s += t % 3 ? " abc 水 " : "🌍🌎";
      for (auto mode : {Mode::full, Mode::prefix}) {
        Capture want[inline_slots]{};
        LargePlan::threads(c.p, s, mode, 0, want, scratch, scalar::Cursor{a});
        auto m = mode == Mode::full ? re->match(s) : re->prefix(s);
        if (mode == Mode::full) assert(re->test(s) == bool(want[0]));
        for (size_t j = 0; j < c.p.names.size(); ++j)
          assert(m[j] == want[j] &&
                 (!want[j] || want[j]->data() == m[j]->data()));
        ++comparisons;
      }
      auto range = re->find_all(s);
      auto it = range.begin();
      size_t n = 0;
      for (size_t pos = 0;;) {
        Capture want[inline_slots]{};
        LargePlan::threads(c.p, s, Mode::search, pos, want, scratch,
                           scalar::Cursor{a});
        if (!want[0]) break;
        assert(it != range.end());
        auto hit = *it;
        for (size_t j = 0; j < c.p.names.size(); ++j)
          assert(hit[j] == want[j] &&
                 (!want[j] || want[j]->data() == hit[j]->data()));
        assert(!want[0]->empty());
        pos = match_end(s, *want[0]);
        ++it;
        ++n;
        ++comparisons;
      }
      assert(it == range.end() && n == range.count());
      for (size_t i : {size_t(0), size_t(1), size_t(2), random() % s.size()}) {
        auto from = rexc::utf8::impl::boundary(s, i);
        Capture want[inline_slots]{};
        LargePlan::threads(c.p, s, Mode::search, from, want, scratch,
                           scalar::Cursor{a});
        auto hit = re->search(s, i);
        assert(want[0] == hit[0] &&
               (!hit || want[0]->data() == hit.view().data()));
        if (!i) assert(re->contains(s) == bool(hit));
        ++comparisons;
      }
    }
  }
}

// Reuse the same DFA across different alphabets. Encountering an unseen
// edge near the end must resume in the current state on that same scalar.
void multiline_chains(std::mt19937& random) {
  constexpr View lines[] = {"",           "東京: 42 µs", "λ:\t٧٧ µs",
                            "名: ９ µs!", "一:",         " 1 µs",
                            "二字:１２",  " 読",         "𠮷: ١٢ µs",
                            "\r",         "Δ: \xff",     "九: ６",
                            "xy: 9 µs",   "t:888",       "漢:\n\n１ µs"};
  for (View pattern :
       {R"((?m)^\p{Han}+:\s+\pN+\s+µs$)", R"((?m)^\pL{2}:\d{2})",
        R"((?m)^\pL+:\s+\pN+\s+µs$)", R"((?m)^\pL+:\s*\d+)",
        R"((?m)^\pL+:\s+\pN+\s+\pL{2})", R"((?m)^\pL+\s*:\s+\pN+\s+µs$)",
        R"((?m)^\s+:列$)", R"((?m)^\pL+:\s+\pN+\s+µs\n)"}) {
    Compiler c{pattern, true};
    scalar::Alphabet a;
    c.parse(&a);
    auto re = rexc::compile(pattern);
    assert(re);
    std::vector<size_t> scratch;
    for (int pass = 0; pass < 64; ++pass) {
      std::string input;
      for (int i = 0; i < 130; ++i) {
        input += lines[random() % std::size(lines)];
        input += '\n';
      }
      if (pass % 2) input += "最後: 12 µs";
      if (pass % 4 == 2) input = std::string(800, '\n') + input;
      size_t total = 0;
      for (size_t pos = 0;;) {
        Capture expected[inline_slots]{};
        LargePlan::threads(c.p, input, Mode::search, pos, expected, scratch,
                           scalar::Cursor{a});
        if (!expected[0]) break;
        ++total;
        pos = match_end(input, *expected[0]);
      }
      assert(re->find_all(input).count() == total);
      ++comparisons;
    }
  }
}

void changing_alphabet(std::mt19937& random) {
  constexpr View words[] = {"Mike", "Ána",  "Κώστας", "Лев",
                            "山田", "שירה", "𠮷野",   "café"};
  constexpr View numbers[] = {"704", "٣٢٩", "２５０", "३२१", "𝟘𝟙𝟚"};
  for (View pattern :
       {R"((?:[\p{L}\p{M}]+ \d{3}, )+)", R"(^(?:[\pL\pM]+ \p{Nd}{3}, )+$)",
        R"((?:[\p{L}\p{M}]+ \d{3}, )+(?:.*?END)?)"}) {
    Compiler c{pattern, true};
    scalar::Alphabet a;
    c.parse(&a);
    auto re = rexc::compile(pattern);
    assert(re);
    DeferredRows<scalar::ScalarRows> cache;
    std::vector<size_t> scratch;
    auto check = [&](View s) {
      Capture want, got;
      LargePlan::threads(c.p, s, Mode::full, 0, &want, scratch,
                         scalar::Cursor{a});
      assert(want == re->match(s)[0]);
      assert(re->test(s) == bool(want));
      if (cache.run(c.p, s, Mode::full, 0, &got, a)) assert(got == want);
      ++comparisons;
    };
    for (int t = 0; t < 32; ++t) {
      std::string input;
      for (int i = 0; i < 90; ++i) {
        input += words[random() % std::min<size_t>(t + 1, std::size(words))];
        input += " ";
        input +=
            numbers[random() % std::min<size_t>(t / 4 + 1, std::size(numbers))];
        input += ", ";
      }
      check(input);
      for (size_t k : {size_t(0), size_t(64), size_t(512), input.size() - 6,
                       input.size() - 1}) {
        check(View(input).substr(0, k));
        for (char bad : {'\n', '\0', '\x80', '\xed', '\xff'}) {
          char saved = std::exchange(input[k], bad);
          check(input);
          input[k] = saved;
        }
      }
      check(input + "END");
      check(input);
    }
  }
}

void cycles(std::mt19937& random) {
  for (View unit : {"a", "ab", "abc", "aaab", "abcde", "abcdefghijklmno",
                    "abcdefghijklmnop"}) {
    std::string pat = "x?((" + std::string(unit) + ")+)+!";
    Compiler c{pat, true};
    c.parse();
    auto result = rexc::bytes::compile(pat);
    assert(result);
    auto& p = c.p;
    std::vector<size_t> scratch(bank_words(p.code.size(), p.names.size()));
    for (int i = 0; i < 80; ++i) {
      std::string text =
          (i % 2 ? "x" : "") + edges::repeat(unit, 1 + random() % 256) + "!";
      if (i % 4 == 2) text[random() % text.size()] = 'X';
      if (i % 4 == 3) text.pop_back();
      Capture ref[3]{}, got[3]{};
      execute(p, text, Mode::full, 0, scratch.data(), ref);
      execute<true>(p, text, Mode::full, 0, scratch.data(), got);
      auto m = result->match(text);
      assert(result->test(text) == bool(ref[0]));
      for (int j = 0; j < 3; ++j) {
        assert(ref[j] == got[j] && ref[j] == m[j]);
        if (ref[j])
          assert(ref[j]->data() == got[j]->data() &&
                 ref[j]->data() == m[j]->data());
      }
      ++comparisons;
    }
  }
  auto re = rexc::bytes::regex<"x(?:abc)+!">;
  std::string s = "x" + edges::repeat("abc", 10000) + "!";
  assert(re.test(s));
  s[145] = '?';
  assert(!re.test(s));
}

// The immutable starting column may be reused only at a true match end.
// Exercise both a one-scalar lookahead and candidates that outlive it.
void dense_counts(std::mt19937& random) {
  for (View pattern :
       {R"(\pL+\s+\pN+)", R"(\p{Han}+\p{Hiragana}{2,})", R"(\pL{1,4}\pN?|\pN+)",
        R"(a(?:b+!|b)|b+)", R"(a\pL{2,6}!|a|b{2,3})", R"(\pL+?$|\pN{1,2})",
        R"(\pL+?!|\pN+|!)", R"(\pL+|\s+|\pN+)"}) {
    Compiler compiler{pattern, true};
    scalar::Alphabet alphabet;
    compiler.parse(&alphabet);
    const auto& p = compiler.p;
    auto re = rexc::compile(pattern);
    assert(re && p.min_bytes && !p.names.captures());
    std::vector<size_t> scratch;
    DeferredRows<scalar::ScalarRows> cache;
    for (View unit : {"a", "abb", "abbbb", "abaabb!", "a 0a 1!", "abc 1 a 23",
                      "読んだ。書いた。鳥。", "🌲山の、森も広い。", "𠮷６えab",
                      "a\xe2\x80"
                      "ab\x80",
                      "a\xed\xa0\x80"
                      "a 4"}) {
      auto original = edges::repeat(unit, 1030 / unit.size() + 1);
      for (int trial = 0; trial < 12; ++trial) {
        auto text = original;
        if (trial > 0) {
          text.resize(512 + random() % 501);
          if (trial & 1)
            text[random() % text.size()] = char(random());
          else
            text.insert(random() % text.size(), 128 + random() % 5, 'b');
        }
        text += trial % 3 ? " a 111!" : "𠮷";
        size_t pos = 0, count = 0;
        for (;;) {
          Capture expected{};
          LargePlan::threads(p, text, Mode::search, pos, &expected, scratch,
                             scalar::Cursor{alphabet});
          if (!expected) break;
          assert(!expected->empty());
          pos = match_end(text, *expected);
          ++count;
        }
        auto n = cache.count(p, text, alphabet);
        if ((n && *n != count) || re->find_all(text).count() != count) {
          std::cerr << "dense count " << pattern << " unit " << unit
                    << " expected " << count << " got " << n.value_or(-1)
                    << " public " << re->find_all(text).count() << '\n';
          std::abort();
        }
        ++comparisons;
      }
    }
  }
}

void saturation() {
  constexpr View pattern = R"((\p{L}*[a][ab]{12})z)";
  Compiler compiler{pattern, true};
  scalar::Alphabet alphabet;
  compiler.parse(&alphabet);
  const auto& p = compiler.p;
  DeferredRows<scalar::ScalarRows> cache;
  auto re = rexc::compile(pattern);
  assert(re);
  std::string s = "a" + std::string(1600, 'b');
  Capture groups[2]{};
  assert(cache.run(p, s, Mode::search, 0, groups, alphabet));
  std::mt19937 rng(71);
  for (int i = 0; i < 10000; i++) s += rng() % 2 ? 'a' : 'b';
  s += "abbbbbbbbbbbbz";
  assert(!cache.run(p, s, Mode::search, 0, groups, alphabet));
  std::vector<size_t> scratch;
  for (int i = 0; i < 2; i++) {
    Capture expected[2]{};
    LargePlan::threads(p, s, Mode::search, 0, expected, scratch,
                       scalar::Cursor{alphabet});
    auto hit = re->search(s);
    for (int j = 0; j < 2; ++j) {
      assert(hit[j] == expected[j]);
      if (hit[j]) assert(hit[j]->data() == expected[j]->data());
    }
    s.pop_back();
  }
}

#ifndef __EMSCRIPTEN__
void concurrency() {
  auto re = rexc::compile(R"((?<word>\p{Han}+)(\p{Hiragana}{2,}))");
  assert(re);
  auto text = edges::repeat("山の、", 1024) + "読んだ";
  auto token = rexc::compile(R"(\pL+!\pN+|\pL+)");
  assert(token);
  auto check = [&] {
    for (int i = 0; i < 20; ++i) {
      auto hit = re->search(text);
      assert(token->prefix("水!９?").view() == "水!９");
      assert(token->prefix("aβ!b").view() == "aβ");
      assert(token->match("水!8") && !token->match("水!?"));
      assert(hit && hit["word"] == "読" && hit[2] == "んだ");
    }
  };
  std::thread a(check), b(check);
  check();
  a.join();
  b.join();
}

#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) {
    sweep(unsigned(std::strtoul(argv[1], nullptr, 10)),
          argc > 2 ? std::atoi(argv[2]) : 1000);
    std::cout << comparisons << " generated comparisons passed\n";
    return 0;
  }
  sweep(620, 256);
  for (auto corpus : edges::corpora) fixtures(corpus.make());
  std::mt19937 random(508);
  for (auto pattern : {R"(\p{Han}+\p{Hiragana}{2,})",
                       R"(\pL{3,8}\s+\pN{2,4})",
                       R"(\pL{1,4}!\pN+)",
                       R"(\b北え\b)",
                       R"(\pL+?|\pL+!)",
                       R"(\pL+!|\pL)",
                       R"(\pL(?:\pL+!\pN)?|\pL\pN)",
                       R"(\pL+!\pN|\pL{1,2})",
                       R"(\pL+\pN*$)",
                       R"(\pL\pN+|\pL+|\pN+)",
                       R"(\pL{1,2}?(?:\pN+|!))",
                       R"(\pL+\s+!北)",
                       R"((\pL+)(!)(\pN+))",
                       R"(\pL+え\pN+)",
                       R"(\pL{1,4}\pN+!😺)",
                       R"(\pL+?北!\pN+)",
                       R"((\p{Han}+)!|a)",
                       R"(\pL*(?:!|北))",
                       R"((\pL+?)\pN?(\pL+)!)",
                       R"(((a|aa)+?)(b|a))",
                       R"((a*?)(a+)(a*))",
                       R"((a|aa)(a*?)(a|ab))",
                       R"((a?)*b)",
                       R"((a*)+b)",
                       R"((a+?)a$|a)",
                       R"((a(?:b|a)*?)b)",
                       R"(^(a+)(b+)?$)",
                       R"(((?:a|ab)+?)b)",
                       R"((a)*?(b)|a+)",
                       R"((a)?b|(a)+)",
                       R"((a|ab)(.*)(a|b))",
                       R"(([^!]+)(.*?)(\p{L}+))",
                       R"((?:a|aa){0,6}b)",
                       R"((a*)(a*)b)",
                       R"((\p{Any})(\p{L}+)?(\p{N}*))",
                       R"((foo|foobar)(.*)(baz|qux))",
                       R"(a|a.*z)",
                       R"((a.*z)|(a))",
                       R"((key|tag)=(.*?)(;|!))",
                       R"((key|tag)=(.*)(;|!))",
                       R"((key|tag)=(.*)(;|!)$)",
                       R"((key)=(.*)(;|北))",
                       R"((key)=(.*?)(;|北)$)",
                       R"(\p{Sc}\pN+)",
                       R"((\p{Han}+)(\p{Hiragana}{2,}))",
                       R"(\pL{2,5}[😺😀]{2,3})",
                       R"((a.*?b)|(a))"})
    compare(pattern, random);
  for (auto pattern : {R"((?m)^\pL+:\s+\d+\s+µs$)", R"((?m)^\pL+:\s+\d+)",
                       R"((?m)^\pL+\s+\d+\s+\pL+$)", R"((?m)^\s+:\d+)",
                       R"((?i)\bCAFÉ\b)", R"((?i)\bΣΊΓΜΑ\b)"})
    compare(pattern, random);
  scalar_columns(random);
  scalar_blocks();
  scalar_alphabets(random);
  utf8_blocks(random);
  scanner_boundaries(random);
  changing_alphabet(random);
  multiline_chains(random);
  cycles(random);
  dense_counts(random);
  saturation();
#ifndef __EMSCRIPTEN__
  concurrency();
#endif
  std::cout << comparisons << " edge comparisons passed\n";
}

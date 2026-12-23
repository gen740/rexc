#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <random>
#include <rexc/detail/jit/jit_arm64.hh>
#include <rexc/detail/jit/jit_x86.hh>
#include <string>
#include <utility>

#include "support/utf8_lowering.hh"

namespace {

using namespace rexc::detail;

template <template <size_t> class E>
void invalid_plans() {
  alignas(16) unsigned char image[2048]{};
  auto p = Compiler{"[ab]+"}.build();
  auto reject = [&](Program bad) { assert(!E<2048>(image).dfa(bad)); };
  assert(E<2048>(image).dfa(p));
  assert(!E<8>(image).dfa(p));
  auto bad = p;
  bad.classes[255] = 255;
  reject(bad);
  bad = p;
  bad.edges.pop_back();
  reject(bad);
  bad = p;
  bad.edges[0] = static_cast<std::uint16_t>(p.rows.size());
  reject(bad);
  bad = p;
  bad.rows.resize(513);
  reject(bad);
  for (int width : {-1, 0, 257}) {
    bad = p;
    bad.width = width;
    reject(bad);
  }
  Direct d;
  d.length = std::size(d.ranges) + 1;
  assert(!E<2048>(image).fixed(d));
  E<2048> writer(image);
  writer.branch(0, View::npos);
  assert(!writer.finish(0));
  assert(!E<2048>(image).finish(View::npos));
}

template <unsigned Bits>
void reach() {
  constexpr auto base = size_t{1} << (Bits - 1);
  std::uint32_t v;
  assert(displacement<Bits>(base, 0, v) && v == base);
  assert(displacement<Bits>(0, base - 1, v) && v == base - 1);
  assert(!displacement<Bits>(base + 1, 0, v));
  assert(!displacement<Bits>(0, base, v));
}

template <class E>
void bad_patches() {
  E emitter;
  emitter.begin();
  emitter.patch(View::npos, 0);
  assert(emitter.failed);
  E slots;
  slots.save(inline_tags);
  assert(slots.failed);
  E expanded;
  expanded.save(2 * Names::compact, 2 * Names::compact);
  assert(expanded.failed);
  E large;
  large.patch(0, View::npos);
  assert(large.failed);
  E row;
  row.repeat_set(16);
  assert(row.failed);
  if constexpr (requires(E& e) { e.skip_set(0); }) {
    E packed;
    packed.skip_set(16);
    assert(packed.failed);
  }

  // A label emitted into the local buffer must remain patchable after
  // growth. The byte immediately beyond the image limit must be rejected.
  E growing;
  growing.word(0x12345678);
  auto branch = growing.branch(E::equal);
  for (size_t i = growing.size(); i < E::max_bytes; ++i) growing.emit({0});
  assert(growing.size() == E::max_bytes && !growing.failed);
  growing.patch(branch, growing.size() - 4);
  std::uint32_t prefix;
  std::memcpy(&prefix, growing.data(), sizeof(prefix));
  assert(!growing.failed && prefix == 0x12345678);
  growing.emit({1});
  assert(growing.failed && growing.size() == E::max_bytes);
}

void bounds() {
  reach<19>();
  reach<26>();
  reach<32>();
  invalid_plans<arm64::Emitter>();
  invalid_plans<x86::Emitter>();
  bad_patches<arm64::LoopEmitter>();
  bad_patches<x86::LoopEmitter>();
  arm64::LoopEmitter arm;
  arm.begin();
  arm.patch(0, 1);
  assert(arm.failed);
  Kernel k;
  TargetCode code;
  assert(!k.publish(code));
  code.begin();
  code.patch(0, View::npos);
  code.finish();
  assert(!k.publish(code) && !k.image && !k.bytes);
  auto p = Compiler{"(a+)b"}.build();
  for (auto& n : p.code)
    if (n.op == Op::save) n.a = inline_tags;
  assert(!Tagged{}.build(p));
  Names names;
  for (size_t i = 1; i < Names::capacity; ++i) names.push_back({});
  assert(names.size() == Names::capacity &&
         names.captures() == Names::capacity - 1);
  try {
    names.push_back({});
    std::abort();
  } catch (rexc::Error) {
  }
}

std::mt19937 rng(740);
unsigned accepted = 0, rejected = 0, jitted = 0, checks = 0;
std::string pattern;

[[noreturn]] void fail(View why, View s = {}) {
  std::cerr << why << " in " << pattern << " on " << s << "\n";
  std::abort();
}

template <class R>
void compare(const R& re, const Program& p, View s, bool utf = false) {
  rexc::base::Vec<size_t> scratch(bank_words(p.code.size(), p.names.size()));
  for (auto mode : {Mode::full, Mode::prefix, Mode::search}) {
    size_t start = mode == Mode::search ? rng() % (s.size() + 1) : 0;
    size_t pos = utf ? rexc::utf8::impl::boundary(s, start) : start;
    Capture out[Names::capacity]{};
    if (p.code.size() <= limit && p.names.size() <= Names::compact)
      execute(p, s, mode, pos, scratch.data(), out);
    else
      LargePlan(p).run(p, s, mode, pos, out, scratch);
    if (utf && out[0]) {
      auto end = size_t(out[0]->data() - s.data()) + out[0]->size();
      if (!rexc::utf8::impl::valid(s.substr(0, end)))
        std::fill_n(out, p.names.size(), Capture{});
    }
    if (mode == Mode::full && re.test(s) != bool(out[0])) fail("test", s);
    auto m = mode == Mode::full     ? re.match(s)
             : mode == Mode::prefix ? re.prefix(s)
                                    : re.search(s, start);
    for (size_t i = 0; i < p.names.size(); ++i) {
      if (out[i] != m[i] || (out[i] && out[i]->data() != m[i]->data()))
        fail("span", s);
    }
    ++checks;
  }
}

void exercise(std::string pat) {
  pattern = std::move(pat);
  auto result = rexc::bytes::compile(pattern);
  Compiler c{pattern, true};
  try {
    c.parse();
  } catch (rexc::Error) {
    if (result) fail("invalid accepted");
    ++rejected;
    return;
  }
  if (!result) fail("unexpected rejection");
  ++accepted;
  jitted += (result->jit_status() == rexc::JitStatus::ready);
  compare(*result, c.p, "");
  compare(*result, c.p, "aaaababb!123");
  std::string s;
  for (unsigned n = rng() % 80; n; --n) s += "aabbc! 0\0\xff"[rng() % 10];
  compare(*result, c.p, s);
  if (accepted % 11 == 0) compare(*result, c.p, std::string(580, 'a') + "b!");
}

void utf_case(std::string pat) {
  pattern = std::move(pat);
  auto r = rexc::utf8::compile(pattern);
  rexc::utf8::impl::Lower b{pattern};
  try {
    b.build();
  } catch (rexc::Error) {
    if (r) fail("invalid UTF-8 accepted");
    ++rejected;
    return;
  }
  Compiler c{b.view(), true};
  try {
    c.parse();
  } catch (rexc::Error) {
    if (r) fail("invalid lowered pattern");
    ++rejected;
    return;
  }
  if (!r) fail("UTF-8 rejected");
  ++accepted;
  for (View s : {"a", "ぁん", "a😀", "\x7f\xc2\x80", "\xf4\x8f\xbf\xbf",
                 "\xc0\x80", "\xed\xa0\x80", "a\xe3\x81", "\xf4\x90\x80\x80"})
    compare(*r, c.p, s, true);
}

std::string generate(int depth) {
  static constexpr View atoms[] = {"a",        "b",      "[a-c]", "[^b]",  "\\d",
                                   "[ab]",     "!",      "(?:)",  "\\x00", ".",
                                   "(?:a|ab)", "(?i:a)", "(a)"};
  static constexpr View repeat[] = {"",      "+",  "?",  "*",  "{0}",
                                    "{1,3}", "*?", "+?", "??", "{2}"};
  std::string s;
  unsigned terms = 1 + rng() % 3;
  while (terms--) {
    if (depth && rng() % 4 == 0) {
      s += rng() % 2 ? "(" : "(?:";
      s += generate(depth - 1);
      if (rng() % 2) s += "|" + generate(depth - 1);
      s += ')';
    } else
      s += atoms[rng() % std::size(atoms)];
    s += repeat[rng() % std::size(repeat)];
  }
  return s;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) rng.seed(std::strtoul(argv[1], nullptr, 10));
  bounds();
  for (unsigned depth : {31, 32, 33, 63, 64, 65, 1024, 65536}) {
    exercise(std::string(depth, '(') + "a" + std::string(depth, ')'));
    std::string p;
    for (unsigned i = 0; i < depth; ++i) p += "(?:";
    exercise(p + "a" + std::string(depth, ')'));
  }
  for (unsigned n :
       {0, 1, 7, 8, 9, 10, 11, 12, 16, 64, 255, 256, 16383, 16384, 16385}) {
    auto rep = "{" + std::to_string(n) + "}";
    exercise("a" + rep);
    exercise("[ab]*a[ab]" + rep + "(?:z|y)");
  }
  for (auto bad : {"(", "[", "(*", "a{999999999999}", "(?<x>a)(?<x>b)", "\\1",
                   "(?:a{16384}){16384}", "(?:(?:){16000}){16000}"}) {
    if (rexc::bytes::compile(bad)) std::abort();
    exercise(bad);
  }
  for (auto atom : {"a", "😀", "[ぁ-ん]", "[一-龯]", ".", "\xc0\x80",
                    "\xf4\x90\x80\x80", "\xed\xa0\x80", "\xe0\x80", "\x80"}) {
    for (auto suffix : {"", "?", "+", "{2}"})
      utf_case("(" + std::string(atom) + ")" + suffix);
  }
  for (int i = 0; i < 600; ++i) {
    auto p = generate(2);
    exercise(p);
    p.insert(rng() % (p.size() + 1), 1, "[}()|?{*\\\xff"[rng() % 10]);
    exercise(p);
  }
  if (std::getenv("REXC_REQUIRE_JIT")) assert(jitted > 50);
  std::cout << accepted << " valid, " << rejected << " rejected, " << jitted
            << " native, " << checks << " differential comparisons\n";
}

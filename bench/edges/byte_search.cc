#define PCRE2_CODE_UNIT_WIDTH 8
#include <hs/hs.h>
#include <pcre2.h>
#include <re2/re2.h>
#include <rure.h>

#include <iomanip>
#include <memory>
#include <rexc/bytes.hh>

#include "byte_cases.hh"
#include "rounds.hh"

namespace {

using namespace std;

// Measure public byte-mode searches on the deterministic cases in
// byte_cases.hh. Compilation, JIT setup and scratch allocation happen
// once per pattern. Check each answer against RE2 before every round.
// Counts cover nonempty, non-overlapping matches. Vectorscan takes part
// in Boolean queries, where stopping at the first accepting end is valid.
void run(const edges::ByteCase& c) {
  auto count = c.op == edges::ByteOperation::count;
  auto rex = rexc::bytes::compile(c.pattern);
  if (!rex) throw runtime_error("rexc compile");
  auto rexc_call = [&]() -> size_t {
    if (count) return rex->find_all(c.text).count();
    return rex->contains(c.text);
  };
  auto pattern = string(c.pattern);
  auto p = reinterpret_cast<const uint8_t*>(c.text.data());
  auto length = c.text.size();

  RE2::Options opts;
  opts.set_encoding(RE2::Options::EncodingLatin1);
  RE2 re2(pattern, opts);
  if (!re2.ok()) throw runtime_error("RE2 compile");
  auto re2_call = [&]() -> size_t {
    if (!count) return re2.Match(c.text, 0, length, RE2::UNANCHORED, nullptr, 0);
    size_t hits = 0, start = 0;
    string_view hit;
    while (re2.Match(c.text, start, length, RE2::UNANCHORED, &hit, 1)) {
      if (hit.empty()) throw runtime_error("empty pattern");
      start = (hit.data() - c.text.data()) + hit.size();
      ++hits;
    }
    return hits;
  };

  unique_ptr<rure, decltype(&rure_free)> rust(
      rure_compile(reinterpret_cast<const uint8_t*>(pattern.data()),
                   pattern.size(), 0, nullptr, nullptr),
      rure_free);
  if (!rust) throw runtime_error("rust regex compile");
  auto rust_call = [&]() -> size_t {
    if (!count) return rure_is_match(rust.get(), p, length, 0);
    size_t total = 0;
    rure_match hit{};
    while (rure_find(rust.get(), p, length, hit.end, &hit)) {
      if (hit.start == hit.end) throw runtime_error("empty pattern");
      ++total;
    }
    return total;
  };
  int error = 0;
  size_t offset = 0;
  unique_ptr<pcre2_code, decltype(&pcre2_code_free)> code(
      pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(),
                    0, &error, &offset, nullptr),
      pcre2_code_free);
  if (!code || pcre2_jit_compile(code.get(), PCRE2_JIT_COMPLETE))
    throw runtime_error("PCRE2 JIT compile");
  unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data(
      pcre2_match_data_create_from_pattern(code.get(), nullptr),
      pcre2_match_data_free);
  unique_ptr<pcre2_jit_stack, decltype(&pcre2_jit_stack_free)> stack(
      pcre2_jit_stack_create(32768, 8388608, nullptr), pcre2_jit_stack_free);
  unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)> context(
      pcre2_match_context_create(nullptr), pcre2_match_context_free);
  if (!data || !context || !stack) throw runtime_error("PCRE2 workspace");
  pcre2_jit_stack_assign(context.get(), nullptr, stack.get());
  auto perl_call = [&]() -> size_t {
    size_t n = 0, pos = 0;
    for (;;) {
      int rc = pcre2_jit_match(code.get(), p, length, pos, 0, data.get(),
                               context.get());
      if (rc == PCRE2_ERROR_NOMATCH) return n;
      if (rc <= 0) throw runtime_error("pcre2 error " + to_string(rc));
      if (!count) return 1;
      auto spans = pcre2_get_ovector_pointer(data.get());
      if (spans[0] == spans[1]) throw runtime_error("empty pattern");
      ++n;
      pos = spans[1];
    }
  };
  // Report both byte offsets. Vectorscan single-match mode can stop at
  // the first accepting end, which has different priority semantics.
  if (c.op == edges::ByteOperation::search) {
    using Span = pair<size_t, size_t>;
    auto span = [&](string_view hit) {
      size_t i = hit.data() - c.text.data();
      return Span{i, i + hit.size()};
    };
    auto first_re2 = [&] {
      string_view hit;
      return re2.Match(c.text, 0, length, RE2::UNANCHORED, &hit, 1) ? span(hit)
                                                                    : Span{};
    };
    auto expected = first_re2();
    constexpr string_view names[] = {"rexc", "rust", "re2", "pcre2-jit"};
    edges::measure_rounds(
        names, expected,
        [&](int i, auto batch) {
          switch (i) {
            case 0:
              batch([&] {
                auto m = rex->search(c.text);
                return m ? span(m.view()) : Span{};
              });
              break;
            case 1:
              batch([&] {
                rure_match m;
                return rure_find(rust.get(), p, length, 0, &m)
                           ? Span{m.start, m.end}
                           : Span{};
              });
              break;
            case 2:
              batch(first_re2);
              break;
            case 3:
              batch([&] {
                int rc = pcre2_jit_match(code.get(), p, length, 0, 0, data.get(),
                                         context.get());
                if (rc == PCRE2_ERROR_NOMATCH) return Span{};
                if (rc <= 0) throw runtime_error("pcre2 error " + to_string(rc));
                auto spans = pcre2_get_ovector_pointer(data.get());
                return Span{spans[0], spans[1]};
              });
              break;
          }
        },
        [&] {
          cout << c.name << ",search," << quoted(pattern, '"', '"') << ','
               << length << ',';
          if (expected == Span{})
            cout << "miss";
          else
            cout << expected.first << ".." << expected.second;
        });
    return;
  }
  auto expected = re2_call();
  auto prefix = [&] {
    cout << c.name << ',' << (count ? "count" : "contains") << ','
         << quoted(pattern, '"', '"') << ',' << c.text.size() << ',' << expected;
  };
  auto dispatch = [&](int i, auto batch) {
    switch (i) {
      case 0:
        batch(rexc_call);
        break;
      case 1:
        batch(rust_call);
        break;
      case 2:
        batch(re2_call);
        break;
      case 3:
        batch(perl_call);
        break;
    }
  };
  if (count) {
    constexpr string_view names[] = {"rexc", "rust", "re2", "pcre2-jit"};
    edges::measure_rounds(names, expected, dispatch, prefix);
  } else {
    hs_database_t* raw = nullptr;
    hs_compile_error_t* err = nullptr;
    if (hs_compile(pattern.c_str(), HS_FLAG_SINGLEMATCH, HS_MODE_BLOCK, nullptr,
                   &raw, &err) != HS_SUCCESS) {
      string msg = err ? err->message : "Vectorscan compile";
      if (err) hs_free_compile_error(err);
      throw runtime_error(msg);
    }
    unique_ptr<hs_database_t, decltype(&hs_free_database)> db(raw,
                                                              hs_free_database);
    hs_scratch_t* scratch = nullptr;
    if (hs_alloc_scratch(raw, &scratch) != HS_SUCCESS)
      throw runtime_error("Vectorscan scratch");
    unique_ptr<hs_scratch_t, decltype(&hs_free_scratch)> tmp(scratch,
                                                             hs_free_scratch);
    auto vectorscan_call = [&]() -> size_t {
      auto stop = [](unsigned, unsigned long long, unsigned long long, unsigned,
                     void*) { return 1; };
      auto rc =
          hs_scan(db.get(), c.text.data(), length, 0, tmp.get(), stop, nullptr);
      if (rc != HS_SUCCESS && rc != HS_SCAN_TERMINATED)
        throw runtime_error("Vectorscan input");
      return rc == HS_SCAN_TERMINATED;
    };
    constexpr string_view names[] = {"rexc", "rust", "re2", "pcre2-jit",
                                     "vectorscan"};
    edges::measure_rounds(
        names, expected,
        [&](int i, auto batch) {
          if (i == 4)
            batch(vectorscan_call);
          else
            dispatch(i, batch);
        },
        prefix);
  }
}

}  // namespace

int main(int argc, char** argv) {
  bool alternate = argc == 2 && string_view(argv[1]) == "alternate";
  if (argc != 1 && !alternate) {
    cerr << "Usage: bytes [alternate]\n";
    return 2;
  }
  auto cases = alternate ? edges::alternate_byte_cases() : edges::byte_cases();
  cout << "case,operation,pattern,bytes,expected,engine,median_ns,ns1,ns2,ns3,"
          "ns4,ns5,ns6,ns7\n";
  for (const auto& c : cases) try {
      run(c);
    } catch (const std::exception& e) {
      std::cerr << c.name << ": " << e.what() << '\n';
      return 1;
    }
}

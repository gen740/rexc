#include <hs/hs.h>
#include <rure.h>

#include <memory>
#include <rexc/experimental/engines.hh>

#include "byte_sets.hh"
#include "rounds.hh"

namespace {

using namespace std;
using Matches = vector<size_t>;

void measure(string_view name, const edges::SetCase& workload) {
  // Judge every engine on the ordered list of all matching pattern IDs,
  // including coincident hits. Compilation and scratch setup are untimed.
  const auto& [sources, text] = workload;
  auto n = unsigned(sources.size());
  vector<string_view> views(sources.begin(), sources.end());
  rexc::experimental::RegexSet combined(views);
  vector<rexc::bytes::Regex> separate;
  vector<const uint8_t*> rust_patterns;
  vector<const char*> hs_patterns;
  vector<size_t> lengths;
  vector<unsigned> flags(n, HS_FLAG_SINGLEMATCH), ids;
  for (auto& p : sources) {
    auto re = rexc::bytes::compile(p);
    if (!re) throw runtime_error("byte compile");
    separate.push_back(*re);
    rust_patterns.push_back(reinterpret_cast<const uint8_t*>(p.data()));
    lengths.push_back(p.size());
    hs_patterns.push_back(p.c_str());
    ids.push_back(ids.size());
  }
  unique_ptr<rure_set, decltype(&rure_set_free)> rust(
      rure_compile_set(rust_patterns.data(), lengths.data(), n, 0, nullptr,
                       nullptr),
      rure_set_free);
  if (!rust) throw runtime_error("Rust set compile");
  hs_database_t* db = nullptr;
  hs_compile_error_t* error = nullptr;
  if (hs_compile_multi(hs_patterns.data(), flags.data(), ids.data(), n,
                       HS_MODE_BLOCK, nullptr, &db, &error) != HS_SUCCESS) {
    string message = error ? error->message : "set compile";
    if (error) hs_free_compile_error(error);
    throw runtime_error(message);
  }
  unique_ptr<hs_database_t, decltype(&hs_free_database)> database(
      db, hs_free_database);
  hs_scratch_t* tmp = nullptr;
  if (hs_alloc_scratch(db, &tmp) != HS_SUCCESS)
    throw runtime_error("set scratch");
  unique_ptr<hs_scratch_t, decltype(&hs_free_scratch)> scratch(tmp,
                                                               hs_free_scratch);
  auto individual = [&] {
    Matches out;
    for (size_t i = 0; i < n; ++i)
      if (separate[i].contains(text)) out.push_back(i);
    return out;
  };
  auto expected = individual();
  auto flags_out = make_unique<bool[]>(n);
  auto indices = [&] {
    Matches out;
    for (size_t i = 0; i < n; ++i)
      if (flags_out[i]) out.push_back(i);
    return out;
  };
  auto other = [&] {
    fill_n(flags_out.get(), n, false);
    rure_set_matches(rust.get(), reinterpret_cast<const uint8_t*>(text.data()),
                     text.size(), 0, flags_out.get());
    return indices();
  };
  auto scan = [&] {
    fill_n(flags_out.get(), n, false);
    auto collect = [](unsigned id, unsigned long long, unsigned long long,
                      unsigned, void* flags) {
      static_cast<bool*>(flags)[id] = true;
      return 0;
    };
    if (hs_scan(db, text.data(), text.size(), 0, scratch.get(), collect,
                flags_out.get()) != HS_SUCCESS)
      throw runtime_error("set scan");
    return indices();
  };
  constexpr string_view engines[] = {"individual", "rexc-set", "rust-set",
                                     "vectorscan"};
  edges::measure_rounds(
      engines, expected,
      [&](int id, auto batch) {
        if (!id) batch(individual);
        if (id == 1) batch([&] { return combined.matches(text); });
        if (id == 2) batch(other);
        if (id == 3) batch(scan);
      },
      [&] {
        cout << name << ',' << n << ',' << text.size() << ',' << expected.size();
      });
}

}  // namespace

int main() {
  cout << "case,patterns,bytes,matched,engine,median_ns,ns1,ns2,ns3,ns4,ns5,ns6,"
          "ns7\n";
  for (unsigned n : {100, 1000}) edges::each_byte_set(n, 1024, measure);
}

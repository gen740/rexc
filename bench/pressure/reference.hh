// Included only by the untimed instrumentation worker.
template <bool Search, int K>
Answer reference(View pattern, View s) {
  using namespace rexc::detail;
  Compiler c{pattern};
  c.parse();
  const auto& p = c.p;
  if (p.names.size() != K + 1) std::abort();
  std::vector<size_t> scratch(4 * p.names.size() * p.code.size());
  Capture out[K + 1]{};
  execute(p, s, Search ? Mode::search : Mode::full, 0, scratch.data(), out);
  Answer a{bool(out[0])};
  if (a.matched)
    for (int i = 1; i <= K; ++i) a.group(s, out[i].value_or(View{}));
  return a;
}

void print_counters() {
  using namespace rexc::detail;
  std::cout << visits << ',' << copies << ',' << copied << ',' << steps << ','
            << built << ',' << fallback << ',' << fallback_at << ',' << resume_at
            << '\n';
}

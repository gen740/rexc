<div class="intro" markdown="1">
<section id="rexc">
<h1>Regular expressions <br>in C++</h1>
<ul class="highlights" aria-label="Library features">
  <li>C++20</li><li>Header-only</li><li>Unicode 16.0</li>
</ul>
<p class="lead">Use rexc to match UTF-8 text or raw bytes. Compile a regex at build time or at runtime with optional JIT.</p>
<ol class="walkthrough">
  <li data-step="pattern"><a href="api.md#creating-a-pattern">Define a pattern.</a> Use <code>regex</code> for a fixed expression or <code>compile</code> for one supplied at runtime.</li>
  <li data-step="prefix"><a href="api.md#matching">Match the prefix.</a> Leave the rest of the message untouched.</li>
  <li data-step="captures"><a href="api.md#captures-and-lifetimes">Read the captures.</a> Each group is a view into the original string.</li>
</ol>
<div class="intro-links">
  <a class="start" id="quick-start" href="../README.md#quick-start">Get started →</a>
  <a class="start secondary" href="benchmarks/full.html">Benchmarks</a>
</div>
</section>

```cpp
#include <iostream>
#include <rexc/static.hh>

constexpr auto entry = rexc::regex<
    R"((?<time>\d\d:\d\d) )"
    R"((?<level>[A-Z]+) )">;

int main() {
  auto line = "09:42 WARN Timeout";
  if (auto m = entry.prefix(line)) {
    auto level = m.group<"level">();
    std::cout << level << " at "
              << m.group<"time">() << '\n';
  }
}
```

</div>

## Explore rexc

<div class="routes">
  <a id="choose-an-operation" href="../README.md#choose-an-operation"><strong>Choose an operation</strong><span>Check a whole string, find a prefix or iterate over all matches.</span></a>
  <a id="scope-and-platforms" href="api.md#pattern-syntax"><strong>Pattern syntax</strong><span>Check supported syntax, Unicode properties and byte mode.</span></a>
  <a href="implementation.md"><strong>Inside the engine</strong><span>Follow a pattern from compilation to search and capture extraction.</span></a>
  <a href="testing.md"><strong>Testing and benchmarks</strong><span>Run the test suites and reproduce the performance measurements.</span></a>
  <a href="benchmarks/full.html"><strong>Full Rebar results</strong><span>Compare search and compile times across 310 workloads, plus heap use on macOS.</span></a>
</div>

<p id="license"><a href="../LICENSE">MIT License</a> © 2026 gen740</p>

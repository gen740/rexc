# Opt-in engine experiments

Run from the repository root on little-endian AArch64 or x86-64 with
SSSE3, executable mappings and C++20. The archived CSVs include earlier raw kernels and
validation-only measurements. The current drivers use public APIs, including
the opt-in experimental wrappers. The recorded runs used Apple
Clang on M3 Max with `-mcpu=native` and GCC 15.2 on i9-9880H with
`-march=native`.

```sh
set -e
mkdir -p build
case "$(uname -m)" in
  arm64|aarch64) cpu=-mcpu=native ;;
  x86_64) cpu=-march=native ;;
esac
for name in utf8 hot tagged parallel search; do
  "${CXX:-c++}" -std=c++20 -O3 "$cpu" -Iinclude "bench/research/$name.cc" -o "build/$name"
  "build/$name"
done
```

[ARM64](arm.csv) and [Intel](intel.csv) report case, input bytes,
expected result and median nanoseconds per call. Each driver calibrates
batches to at least 3 ms and times seven batches in fixed order.
Compilation, cache population and JIT page setup are outside timing.
No confidence intervals or hardware cycle counts were collected.

- UTF-8 counts matches in repeated mixed text with `find_all().count()`.
  Byte and scalar dot have different result counts.
- Hot compares the default engine with `LoopDfa` on long and short inputs
  and checks all 256 byte values.
- Search compares the portable and automatic backends on long recurring
  byte and UTF-8 paths. Both use the public matching API. Set `REXC_REQUIRE_JIT=1` to require native cycle
  publication on the byte workload. This driver was added after the
  original CSV snapshots. [Search medians](search.csv) record the results
  on both machines.
- Tagged compares full matches on a synthetic five-capture log row.
  Truncations and all single-byte substitutions check every `TaggedDfa`
  group against `match()`, including its address in the input.
- Parallel checks `ChunkDfa` against `test()` and uses seeded nine-letter uppercase
  dictionaries. Each input has a late match after 128 KiB of lowercase
  or uppercase text. Dictionary results are checked against the earliest
  occurrence found with `std::string_view::find` for each word.

# Opt-in engine experiments

Run from the repository root on little-endian AArch64 or x86-64 with
SSSE3, executable mappings and C++20. The recorded runs used Apple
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

- UTF-8 counts spans of repeated mixed text. Byte and scalar dot have
  different result counts.
- Hot compares the default engine, lazy scalar transitions, SIMD and
  generated state loops. It checks the number of native states and tests
  all 256 byte values against the regular engine.
- Search compares the portable and automatic backends on long recurring
  byte and UTF-8 paths. Both include the public API overhead and the UTF-8
  rows include validation. Set `REXC_REQUIRE_JIT=1` to require native cycle
  publication on the byte workload. This driver was added after the
  original CSV snapshots. [Search medians](search.csv) record the results
  on both machines.
- Tagged compares full matches on a synthetic five-capture log row.
  The raw kernel writes tag offsets. The groups row also materializes
  views. Truncations and all single-byte substitutions are checked
  against unfiltered Thompson execution.
- Parallel checks chunk boundaries and uses seeded nine-letter uppercase
  dictionaries. Each input has a late match after 128 KiB of lowercase
  or uppercase text. Indexed checks candidates with the same first byte.
  Raw Fat Teddy has no saturation fallback. The adaptive version switches
  to the index when candidate blocks become dense.

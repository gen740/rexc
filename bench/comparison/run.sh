#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build/comparison
nix build --impure --no-link --print-out-paths -f bench/comparison/deps.nix > build/comparison/paths
flags=()
while read -r prefix; do
  if [[ -d "$prefix/include" ]]; then flags+=(-isystem "$prefix/include"); fi
  if [[ -d "$prefix/lib" ]]; then flags+=(-L"$prefix/lib"); fi
done < build/comparison/paths
arch=-march=native
if [[ $(uname -m) == arm64 || $(uname -m) == aarch64 ]]; then arch=-mcpu=native; fi
"${CXX:-clang++}" -std=c++20 -O3 -DNDEBUG "$arch" -Iinclude "${flags[@]}" \
  bench/comparison/main.cc -lre2 -lpcre2-8 -lrure -lhs -o build/comparison/compare
"${CXX:-clang++}" -std=c++20 -O3 -DNDEBUG "$arch" -Iinclude "${flags[@]}" \
  bench/comparison/cost.cc -lre2 -lpcre2-8 -lrure -lhs -o build/comparison/cost
build/comparison/compare > build/comparison/results.csv
build/comparison/cost > build/comparison/cost.csv
python3 bench/comparison/stress.py build/comparison/compare > build/comparison/stress.csv

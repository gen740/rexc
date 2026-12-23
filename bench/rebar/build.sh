#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
flags=()
while read -r prefix; do
  if [[ -d "$prefix/include" ]]; then flags+=(-isystem "$prefix/include"); fi
  if [[ -d "$prefix/lib" ]]; then flags+=(-L"$prefix/lib"); fi
done < build/comparison/paths
arch=-march=native
if [[ $(uname -m) == arm64 || $(uname -m) == aarch64 ]]; then arch=-mcpu=native; fi
if [[ ${1:-} == full || ${1:-} == heap ]]; then
  target=compare
  if [[ $1 == heap ]]; then
    flags+=(-DREXC_BENCH_HEAP)
    target=heap
  fi
  mkdir -p build/full
  "${CXX:-clang++}" -std=c++20 -O3 -DNDEBUG "$arch" -Iinclude "${flags[@]}" bench/rebar/full.cc -lre2 -lpcre2-8 -lrure -o "build/full/$target"
  exit
fi
target=compare
if [[ ${1:-} == memory ]]; then
  flags+=(-DMEMORY)
  target=memory
fi
"${CXX:-clang++}" -std=c++20 -O3 -DNDEBUG "$arch" -Iinclude -iquote build/external -DCOMPARE "${flags[@]}" bench/rebar/runner.cc -lre2 -lpcre2-8 -lrure -o "build/external/$target"

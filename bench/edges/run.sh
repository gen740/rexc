#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=build/edges
mkdir -p "$out"
arch=-march=native
case "$(uname -m)" in arm64|aarch64) arch=-mcpu=native;; esac
flags=(-O3 -DNDEBUG -std=c++20 "$arch" -I"${HEADERS:-include}")
while read -r prefix; do
  if [[ -d "$prefix/include" ]]; then flags+=(-isystem "$prefix/include"); fi
  if [[ -d "$prefix/lib" ]]; then flags+=(-L"$prefix/lib"); fi
done < build/comparison/paths
case ${1:-edges} in
  edges) name=edges; src=main; libs=(-lpcre2-8 -lrure) ;;
  static)
    name=static; src=main; libs=(-lpcre2-8 -lrure)
    "${CXX:-clang++}" -std=c++20 bench/edges/patterns.cc -o "$out/patterns"
    "$out/patterns" > "$out/patterns.inc"
    flags+=(-DREXC_EDGE_STATIC -I"$out")
    ;;
  bytes) name=bytes; src=byte_search; libs=(-lhs -lpcre2-8 -lrure -lre2) ;;
  sets) name=sets; src=sets; libs=(-lhs -lrure) ;;
  *) exit 2 ;;
esac
"${CXX:-clang++}" "${flags[@]}" "bench/edges/$src.cc" "${libs[@]}" -o "$out/$name"
"$out/$name"

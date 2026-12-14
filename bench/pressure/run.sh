#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
here=bench/pressure
out=build/pressure
mkdir -p "$out"
arch=-march=native
case "$(uname -m)" in arm64|aarch64) arch=-mcpu=native;; esac
flags=(-O3 -DNDEBUG -std=c++20 "$arch")
includes=${HEADERS:-include}
args=()
libs=()
name=pressure
if [[ ${1:-} == --baseline ]]; then
  name=baseline
  args=(--baseline)
  flags+=(-DDYNAMIC_ONLY)
else
  while read -r prefix; do
    if [[ -d "$prefix/include" ]]; then flags+=(-isystem "$prefix/include"); fi
    if [[ -d "$prefix/lib" ]]; then libs+=(-L"$prefix/lib"); fi
  done < build/comparison/paths
  libs+=(-lre2 -lpcre2-8 -lrure)
fi
py=${PYTHON:-python3}
"$py" "$here/trace.py" "$includes" "$out/$name-trace"
"${CXX:-clang++}" -std=c++20 -O2 -DDYNAMIC_ONLY -DTRACE_PRESSURE -I"$out/$name-trace" "$here/worker.cc" -o "$out/$name-count"
"${CXX:-clang++}" "${flags[@]}" -I"$includes" "$here/worker.cc" ${libs[@]+"${libs[@]}"} -o "$out/$name"
"$py" "$here/run.py" "$out/$name" "$out/$name-count" ${args[@]+"${args[@]}"} > "$out/$name.csv"

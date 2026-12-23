#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/wasm
for target in scalar simd; do
  flags=(-std=c++20 -O2 -Iinclude -sSTACK_SIZE=2097152 -sENVIRONMENT=node)
  if [[ $target == simd ]]; then flags+=(-msimd128); fi
  dest="build/wasm/nostd-$target.js"
  em++ "${flags[@]}" -nostdinc++ -nostdlib++ -fno-exceptions -fno-rtti tests/nostd.cc -o "$dest"
  node "$dest"
  for suite in test static search utf8 unicode fowler edges static_edges byte_edges; do
    dest="build/wasm/$suite-$target.js"
    em++ "${flags[@]}" -fexceptions -iquote build/fixtures "tests/$suite.cc" -o "$dest"
    node "$dest"
  done
done

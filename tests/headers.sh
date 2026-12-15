#!/usr/bin/env bash
# Compile each entry point in isolation and inspect the compiler's include tree.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/headers
for header in static dynamic rexc utf8_static utf8_dynamic utf8 unicode_static; do
  api=rexc
  if [[ $header == unicode_static ]]; then api=rexc::unicode; fi
  if [[ $header == utf8* ]]; then api=rexc::utf8; fi
  {
    echo "#include <rexc/$header.hh>"
    echo "namespace api = $api;"
    if [[ $header != *dynamic ]]; then
      echo 'static_assert(rexc::test(api::regex<"a+">, "aa"));'
    fi
    if [[ $header != *static ]]; then
      echo 'bool check() { auto r = api::compile("a+"); return r && rexc::test(*r, "aa"); }'
    fi
  } >"build/headers/$header.cc"
  deps="build/headers/$header.d"
  "${CXX:-c++}" -std=c++20 -Iinclude -fsyntax-only -MMD -MF "$deps" "build/headers/$header.cc"
  test -s "$deps"
  case $header in
    *static) forbidden='rexc/(dynamic|detail/(compiled|jit[^/ ]*))\.hh' ;;
    *dynamic) forbidden='rexc/(static|detail/static_plan)\.hh' ;;
    *) continue ;;
  esac
  if grep -E "$forbidden" "$deps"; then
    echo "Unexpected dependency in $header.hh" >&2
    exit 1
  fi
done

#!/usr/bin/env bash
# Compile each entry point in isolation and inspect the compiler's include tree.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/headers

# Compile both engines in isolation. The C driver links
# only platform support, so a dependency on the C++ runtime fails here.
flags=(-std=c++20 -Iinclude -nostdinc++ -fno-exceptions -fno-rtti)
if [[ -n ${REXC_REQUIRE_JIT:-} ]]; then flags+=(-DREXC_TEST_NATIVE); fi
"${CXX:-c++}" "${flags[@]}" \
  -c tests/nostd.cc -o build/headers/nostd.o
"${CC:-cc}" build/headers/nostd.o -o build/headers/nostd
build/headers/nostd

# Timed adapters must compile against the public API. Only the separate
# pressure oracle and generated trace builds inspect engine internals.
for source in bench/*/*.cc bench/*/*.hh; do
  [[ $source == bench/pressure/reference.hh ]] && continue
  if grep -nE 'rexc/detail/|::(detail|impl)::|::(detail|impl);|REXC_DETAIL_' "$source"; then
    echo "Private engine dependency in $source" >&2
    exit 1
  fi
done

for header in static dynamic rexc bytes_static bytes_dynamic bytes diagnostics experimental/engines; do
  mkdir -p "build/headers/$(dirname "$header")"
  api=rexc
  if [[ $header == bytes* ]]; then api=rexc::bytes; fi
  {
    echo "#include <rexc/$header.hh>"
    echo "namespace api = $api;"
    if [[ $header == diagnostics ]]; then
      echo 'auto size_of_code(const rexc::Regex& re) { return rexc::diagnostics::code_size(re); }'
    elif [[ $header == experimental/* ]]; then
      echo 'using Loop = rexc::experimental::LoopDfa;'
    else
      if [[ $header != *dynamic ]]; then
        echo 'static_assert(api::regex<"a+">.test("aa"));'
      fi
      if [[ $header != *static ]]; then
        echo 'bool check() { auto r = api::compile("a+"); return r && r->test("aa"); }'
      fi
    fi
  } >"build/headers/$header.cc"
  deps="build/headers/$header.d"
  "${CXX:-c++}" "${flags[@]}" -fsyntax-only -MMD -MF "$deps" "build/headers/$header.cc"
  test -s "$deps"
  case $header in
    *static) forbidden='rexc/(dynamic|detail/(compiler/compiled|jit/[^/ ]*))\.hh' ;;
    *dynamic) forbidden='rexc/(static|detail/compiler/static_plan)\.hh' ;;
    bytes*) forbidden='rexc/(static|dynamic|detail/unicode/[^/ ]*)\.hh' ;;
    *) continue ;;
  esac
  if grep -E "$forbidden" "$deps"; then
    echo "Unexpected dependency in $header.hh" >&2
    exit 1
  fi
done

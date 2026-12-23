#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

usage() {
  cat <<'HELP'
Usage: bash bench/run.sh COMMAND

  quick     Measure date matching, year extraction and compile costs (rexc only)
  planner   Sweep nearby patterns and input sizes (CMake, C++20)
  edges     Compare Unicode, captures, byte searches and overlapping sets
  source    Search headers and programs from a pinned Git revision
  check     Prepare Rebar inputs and validate the dynamic adapters
  dynamic   Measure runtime compilation and search on all 310 workloads
  heap      Measure retained heap for individual runtime regexes on macOS
  static    Measure C++ compilation and search with rexc and CTRE
  rebar     Run dynamic and static in sequence

Rebar requires Git, Nix, Python 3.11+ and C++20. Set CXX to choose a compiler
and JOBS to limit parallel builds. See bench/README.md for output files.
HELP
}

if (( $# > 1 )); then usage >&2; exit 2; fi
mode=${1:---help}
case "$mode" in
  -h|--help) usage; exit ;;
  quick|planner)
    out=build/bench-local
    cmake -S . -B "$out" -DCMAKE_BUILD_TYPE=Release -DREXC_BUILD_BENCH=ON
    if [[ $mode == quick ]]; then
      cmake --build "$out" --parallel "${JOBS:-2}" --target rexc_bench rexc_compile_bench
      "$out/rexc_bench" | tee "$out/match.txt"
      "$out/rexc_compile_bench" | tee "$out/compile.csv"
    else
      cmake --build "$out" --parallel "${JOBS:-2}" --target rexc_planner_bench
      "$out/rexc_planner_bench" > "$out/planner.csv"
      echo "Wrote $out/planner.csv"
    fi
    exit ;;
  heap)
    if [[ $(uname -s) != Darwin ]]; then
      echo "The heap benchmark uses macOS malloc zone statistics." >&2
      exit 2
    fi ;;
  source|edges|check|dynamic|static|rebar) ;;
  *) usage >&2; exit 2 ;;
esac

export CXX=${CXX:-clang++}
if [[ $mode != edges && $mode != source ]]; then
  python3 -B bench/rebar/suite.py
  python3 -B bench/rebar/full.py prepare
fi
mkdir -p build/comparison
out=build/full/results
mkdir -p "$out"
# Only replace a complete output after its producer succeeds.
tmp=$(mktemp -d build/bench-run.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
nix build --impure --no-link --print-out-paths -f bench/comparison/deps.nix > "$tmp/paths"
mv "$tmp/paths" build/comparison/paths

if [[ $mode == edges || $mode == source ]]; then
  out=build/edges
  pin=(env)
  if [[ -n ${BENCH_CPU:-} ]]; then pin=(taskset -c "$BENCH_CPU"); fi
  if [[ $mode == source ]]; then
    bash bench/rebar/build.sh full
    mkdir -p "$out"
    for input in source programs; do
      "${pin[@]}" python3 -B bench/edges/source.py build/full/compare "$tmp/$input" "$input"
      mv "$tmp/$input/results.csv" "$out/$input.csv"
      mv "$tmp/$input/events.csv" "$out/$input-events.csv"
      echo "Wrote $out/$input.csv and $out/$input-events.csv"
    done
    exit
  fi
  edge_csv() {
    local file=$1
    shift
    "${pin[@]}" "$@" > "$tmp/$file.csv"
    mv "$tmp/$file.csv" "$out/$file.csv"
    echo "Wrote $out/$file.csv"
  }
  for suite in edges static bytes sets; do
    edge_csv "$suite" bash bench/edges/run.sh "$suite"
    if [[ $suite == edges || $suite == static ]]; then
      for corpus in text prose records mixed; do
        edge_csv "$suite-$corpus" "$out/$suite" "$corpus"
      done
    elif [[ $suite == bytes ]]; then
      edge_csv bytes-alternate "$out/bytes" alternate
    fi
  done
  exit
fi

measure() {
  local file=$1
  shift
  python3 -B "$@" > "$tmp/$file"
  mv "$tmp/$file" "$out/$file"
  echo "Wrote $out/$file"
}

if [[ $mode == heap ]]; then
  bash bench/rebar/build.sh heap
  measure heap.csv bench/rebar/heap.py
  exit
fi
if [[ $mode != static ]]; then
  bash bench/rebar/build.sh full
  python3 -B bench/rebar/check_full.py
  python3 -B bench/rebar/check_blocked.py
  if [[ $mode == check ]]; then exit; fi
  # Both metrics share one precomputed case order and one audit trail.
  runner=(python3 -B bench/rebar/full.py run --output "$tmp/dynamic")
  if [[ -n ${BENCH_CPU:-} ]]; then runner=(taskset -c "$BENCH_CPU" "${runner[@]}"); fi
  {
    "$CXX" --version
    uname -smr
    if [[ $(uname -s) == Darwin ]]; then
      sysctl -n machdep.cpu.brand_string || true
    else
      grep -m1 '^model name' /proc/cpuinfo || true
    fi
    sed 's|.*/||' build/comparison/paths
  } > "$tmp/system.txt"
  "${runner[@]}"
  mv "$tmp/system.txt" "$out/system.txt"
  for file in latest.csv complement.csv plan.json events.csv run.json; do
    mv "$tmp/dynamic/$file" "$out/$file"
    echo "Wrote $out/$file"
  done
fi
if [[ $mode != dynamic ]]; then
  measure static-time.csv bench/rebar/static_time.py
fi

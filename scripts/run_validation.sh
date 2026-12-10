#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build-rel}"
PARALLEL_JOBS="${PARALLEL_JOBS:-4}"
BASELINE_COUNT="${BASELINE_COUNT:-10000}"
RUN_FIVE_MILLION="${RUN_FIVE_MILLION:-1}"

if [[ -d /Library/Developer/CommandLineTools/usr/bin ]]; then
    export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"
    export DEVELOPER_DIR="/Library/Developer/CommandLineTools"
fi

CMAKE_ARGS=(-S "$ROOT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release)
if [[ -n "${CMAKE_AR:-}" ]]; then
    CMAKE_ARGS+=("-DCMAKE_AR=$CMAKE_AR")
fi
if [[ -n "${CMAKE_RANLIB:-}" ]]; then
    CMAKE_ARGS+=("-DCMAKE_RANLIB=$CMAKE_RANLIB")
fi

cmake "${CMAKE_ARGS[@]}"
cmake --build "$BUILD_DIR" --parallel "$PARALLEL_JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure

"$BUILD_DIR/rect_union_compare_baseline" \
    --count "$BASELINE_COUNT" --seed 20261211

if [[ "$RUN_FIVE_MILLION" == "1" ]]; then
    "$BUILD_DIR/rect_union_bench" \
        --count 5000000 --mode random --seed 20261211
fi

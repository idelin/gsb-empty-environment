#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${WSB_BUILD_DIR:-$ROOT/build-release}"
COMPILER="${CXX:-clang++}"
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || printf '2')"

CMAKE_ARGS=(
  -S "$ROOT"
  -B "$BUILD_DIR"
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_CXX_COMPILER="$COMPILER"
)

COMPILER_PATH="$(command -v "$COMPILER" 2>/dev/null || printf '%s' "$COMPILER")"
REAL_COMPILER="$(readlink -f "$COMPILER_PATH" 2>/dev/null || printf '%s' "$COMPILER_PATH")"
COMPILER_DIR="$(dirname "$REAL_COMPILER")"
if [[ -x "$COMPILER_DIR/ar" && -x "$COMPILER_DIR/ranlib" ]]; then
  CMAKE_ARGS+=(
    -DCMAKE_AR="$COMPILER_DIR/ar"
    -DCMAKE_RANLIB="$COMPILER_DIR/ranlib"
  )
fi

cmake "${CMAKE_ARGS[@]}"
cmake --build "$BUILD_DIR" -j"$JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "== Target case: N=200000 K=128 =="
"$BUILD_DIR/wsb_bench" 200000 128 1 random "${WSB_TARGET_REPEATS:-5}" dcroll

echo "== Degenerate profiles =="
for profile in ties zeros extreme clusters; do
  "$BUILD_DIR/wsb_bench" 200000 128 1 "$profile" 1 dcroll | head -2
done

echo "== Conventional O(KN^2) reference at N=1000 K=128 =="
"$BUILD_DIR/wsb_reference" 1000 128 1
"$BUILD_DIR/wsb_bench" 1000 128 1 random 3 dcroll | head -2

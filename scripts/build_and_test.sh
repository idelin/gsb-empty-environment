#!/usr/bin/env bash
# Reproducible configure + build + CTest for the BPSec engine.
# Uses the platform toolchain on PATH; in the benchmark sandbox it also picks
# up the bundled clang/cmake shipped under ../run-1/<task>/bin.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"

# Prefer a bundled toolchain when the standard PATH lacks a working cmake/clang.
for candidate in "$ROOT"/../run-1/*/bin; do
  if [ -x "$candidate/cmake" ] && [ -x "$candidate/c++" ]; then
    export PATH="$candidate:$PATH"
    export CC="${CC:-$candidate/cc}"
    export CXX="${CXX:-$candidate/c++}"
  fi
done

cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Debug}"
cmake --build "$BUILD_DIR" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo
echo "Artifacts:"
echo "  static library : $BUILD_DIR/libbpsec.a"
echo "  unit tests     : $BUILD_DIR/bpsec_tests"
echo "  demo/attack matrix: $BUILD_DIR/bpsec_demo"

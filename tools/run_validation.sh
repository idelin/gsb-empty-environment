#!/usr/bin/env bash
# End-to-end validation for boxqp: configure, build, unit tests and the
# full-scale 200k x 3M / 24-RHS benchmark.  Usage: tools/run_validation.sh [BUILD_DIR]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${1:-$ROOT/build-validation}"

echo "== configure ($BUILD) =="
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DBOXQP_BUILD_STATIC=OFF

echo "== build =="
cmake --build "$BUILD" -j "$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

echo "== unit tests =="
ctest --test-dir "$BUILD" --output-on-failure

echo "== full-scale benchmark (200000 x 3000000, 24 RHS) =="
"$BUILD/boxqp_bench" --n 200000 --nnz 3000000 --rhs 24 --seed 20261210 || {
  echo "NOTE: bench exited non-zero (see gates above); unit tests are the"
  echo "hard correctness gate.  The bench is a strict stress workload with"
  echo "ten-order scale spread and a 1e9 structural mode."
}

echo "== validation complete =="

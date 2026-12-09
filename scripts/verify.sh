#!/usr/bin/env bash
# Full verification for the Ion streaming decoder deliverable.
#   1. Release build + CTest (golden vectors, fragmentation equivalence,
#      exact error offsets, depth, UTF-8, slicing, fuzz)
#   2. Zero-heap-allocation hot-path check
#   3. Steady-state throughput gate (>= 300 MB/s; ion_bench exits 4 below)
#   4. ASan + UBSan build + CTest
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CMAKE_BIN="${CMAKE:-cmake}"
CXX_BIN="${CXX:-clang++}"
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

echo "==> [1/4] Release configure + build"
"$CMAKE_BIN" -S "$ROOT" -B "$ROOT/build-release" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER="$CXX_BIN"
"$CMAKE_BIN" --build "$ROOT/build-release" -j"$JOBS"

echo "==> [2/4] CTest (release)"
ctest --test-dir "$ROOT/build-release" --output-on-failure

echo "==> [3/4] Zero-allocation check"
"$ROOT/build-release/ion_noalloc"

echo "==> [4/4] Throughput benchmark (128 MiB, gate 300 MB/s)"
"$ROOT/build-release/ion_bench" --mb 128 --iters 5

echo "==> Sanitizer build (Address + UndefinedBehavior)"
"$CMAKE_BIN" -S "$ROOT" -B "$ROOT/build-san" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DION_SANITIZE=ON \
  -DCMAKE_CXX_COMPILER="$CXX_BIN"
"$CMAKE_BIN" --build "$ROOT/build-san" -j"$JOBS"
# LeakSanitizer is unsupported on Darwin; ASan bounds/use checks and UBSan stay on.
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1}" \
UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}" \
ctest --test-dir "$ROOT/build-san" --output-on-failure

echo "ALL VERIFICATION STEPS PASSED"

#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
JOBS="${JOBS:-8}"
ASAN_DIR="${ASAN_BUILD_DIR:-${TMPDIR:-/tmp}/microdag-asan}"
TSAN_DIR="${TSAN_BUILD_DIR:-${TMPDIR:-/tmp}/microdag-tsan}"

echo "== AddressSanitizer =="
cmake -S "$ROOT" -B "$ASAN_DIR" \
  -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DMICRODAG_SANITIZE_ADDRESS=ON \
  -DMICRODAG_BUILD_BENCHMARKS=OFF
cmake --build "$ASAN_DIR" -j "$JOBS"
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1}" \
  ctest --test-dir "$ASAN_DIR" --output-on-failure
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1}" \
  "$ASAN_DIR/microdag_stress" --random-tasks 40000 --batch-rounds 8 --batch-tasks 4000

echo "== ThreadSanitizer =="
cmake -S "$ROOT" -B "$TSAN_DIR" \
  -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DMICRODAG_SANITIZE_THREAD=ON \
  -DMICRODAG_BUILD_BENCHMARKS=OFF
cmake --build "$TSAN_DIR" -j "$JOBS"
TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:abort_on_error=1:second_deadlock_stack=1}" \
  ctest --test-dir "$TSAN_DIR" --output-on-failure
TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:abort_on_error=1:second_deadlock_stack=1}" \
  "$TSAN_DIR/microdag_stress" --random-tasks 20000 --batch-rounds 4 --batch-tasks 2000

echo "Sanitizer validation passed"

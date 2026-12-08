#!/usr/bin/env bash
# Full acceptance validation:
#   1. Release configure/build + ctest (unit, quick/default stress, bench smoke)
#   2. 12 M fps throughput gate on the contended 8-thread wrap/full profile
#   3. AddressSanitizer extreme stress (zero out-of-bounds)
#   4. ThreadSanitizer extreme stress (zero data races)
#
# Build trees live under $TMPDIR when set (the shared /tmp is unavailable in
# the target sandbox). Override with GSB_RELEASE_DIR / GSB_ASAN_DIR / GSB_TSAN_DIR.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP="${TMPDIR:-/tmp}"
RELEASE_DIR="${GSB_RELEASE_DIR:-$TMP/gsb-mpsc-release}"
ASAN_DIR="${GSB_ASAN_DIR:-$TMP/gsb-mpsc-asan}"
TSAN_DIR="${GSB_TSAN_DIR:-$TMP/gsb-mpsc-tsan}"
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 8)"

# Work around sandboxed sysctl in some shells; getconf is preferred above.
export CMAKE_BUILD_PARALLEL_LEVEL="$JOBS"

section() { printf '\n==================== %s ====================\n' "$*"; }

section "1/4 Release build + ctest"
cmake -S "$ROOT" -B "$RELEASE_DIR" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$RELEASE_DIR" --parallel "$JOBS"
ctest --test-dir "$RELEASE_DIR" --output-on-failure

section "2/4 Throughput gate (median of trials, >= 12,000,000 frames/s)"
export GSB_BUILD_DIR="$RELEASE_DIR"
GSB_BENCH_TRIALS="${GSB_BENCH_TRIALS:-3}" bash "$ROOT/scripts/run_bench.sh"

section "3/4 AddressSanitizer stress"
cmake -S "$ROOT" -B "$ASAN_DIR" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGSB_SANITIZE_ADDRESS=ON
cmake --build "$ASAN_DIR" --target gsb_unit_tests gsb_stress_test --parallel "$JOBS"
"$ASAN_DIR/tests/gsb_unit_tests"
# LeakSanitizer is unavailable on Darwin; do not request detect_leaks there.
ASAN_OPTIONS="${ASAN_OPTIONS:-abort_on_error=1:halt_on_error=1}" \
  "$ASAN_DIR/tests/gsb_stress_test" \
  --producers 8 --frames 400000 --capacity 16384 \
  --payload-max 96 --cancel 0.15 --chunk 2048

section "4/4 ThreadSanitizer stress"
cmake -S "$ROOT" -B "$TSAN_DIR" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGSB_SANITIZE_THREAD=ON
cmake --build "$TSAN_DIR" --target gsb_unit_tests gsb_stress_test --parallel "$JOBS"
TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}" \
  "$TSAN_DIR/tests/gsb_unit_tests"
TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}" \
  "$TSAN_DIR/tests/gsb_stress_test" \
  --producers 8 --frames 120000 --capacity 32768 \
  --payload-max 96 --cancel 0.15 --chunk 4096

section "ALL VALIDATION CHECKS PASSED"

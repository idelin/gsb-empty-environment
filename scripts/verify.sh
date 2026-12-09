#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${ROOT}/build"
SAN_BUILD="${ROOT}/build-asan"
CMAKE_BIN="${CMAKE:-cmake}"
CTEST_BIN="${CTEST:-ctest}"
JOBS="${JOBS:-4}"
FUZZ_ITERATIONS="${FUZZ_ITERATIONS:-20000}"
SAN_FUZZ_ITERATIONS="${SAN_FUZZ_ITERATIONS:-20000}"

echo "== Release build and tests =="
"${CMAKE_BIN}" -S "${ROOT}" -B "${BUILD}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DMCAP_BUILD_LIBFUZZER=OFF
"${CMAKE_BIN}" --build "${BUILD}" --parallel "${JOBS}"
"${CTEST_BIN}" --test-dir "${BUILD}" --output-on-failure
"${BUILD}/mcap_fuzz_check" "${FUZZ_ITERATIONS}" "$(date +%s)"

echo "== ASan/UBSan build and fuzzing =="
SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1"
"${CMAKE_BIN}" -S "${ROOT}" -B "${SAN_BUILD}" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="${SAN_FLAGS}" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" \
  -DMCAP_BUILD_LIBFUZZER=OFF
"${CMAKE_BIN}" --build "${SAN_BUILD}" --parallel "${JOBS}"
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}" \
UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}" \
  "${CTEST_BIN}" --test-dir "${SAN_BUILD}" --output-on-failure
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}" \
UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}" \
  "${SAN_BUILD}/mcap_fuzz_check" "${SAN_FUZZ_ITERATIONS}" "$(date +%s)"

if [[ "${RUN_BENCH:-0}" == "1" ]]; then
  echo "== Throughput benchmark =="
  BENCH_FILE="${TMPDIR:-/tmp}/mcap-stream-bench-${BENCH_MIB:-256}.mcap"
  "${BUILD}/mcap_generate" "${BENCH_FILE}" --mib "${BENCH_MIB:-256}"
  "${BUILD}/mcap_bench" "${BENCH_FILE}" 65536
fi

echo "All verification steps passed."

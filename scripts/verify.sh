#!/usr/bin/env bash
# One-command verification for the gsb streaming varint unpacker.
#
# Builds the C++20 project (library header + CLI + unit/fuzz tests + stress +
# benchmark), runs CTest and enforces the single-core throughput gate.
#
# Environment overrides:
#   BUILD_DIR    build directory (default: <repo>/build-verify)
#   BENCH_BYTES  total bytes for the throughput run (default: 1 GiB)
#   CMAKE        cmake executable (default: cmake from PATH)
#
# Usage: bash scripts/verify.sh
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build-verify}"
BENCH_BYTES="${BENCH_BYTES:-1073741824}"
CMAKE_BIN="${CMAKE:-cmake}"

echo "== configure (Release, C++20)"
"${CMAKE_BIN}" -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release

echo "== build"
"${CMAKE_BIN}" --build "${BUILD_DIR}" --parallel "$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

echo "== ctest (unit golden/offset/equivalence/fuzz + quick memory stress)"
(cd "${BUILD_DIR}" && ctest --output-on-failure)

echo "== throughput gate (mixed metric frames, >= 350 MB/s)"
"${BUILD_DIR}/bench_throughput" --bytes "${BENCH_BYTES}" --pattern mixed --check 350
"${BUILD_DIR}/bench_throughput" --bytes "${BENCH_BYTES}" --pattern tiny

echo "VERIFY OK"

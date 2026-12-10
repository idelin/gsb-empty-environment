#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT}/build"
CMAKE_BIN="${CMAKE:-cmake}"
CTEST_BIN="${CTEST:-ctest}"

mkdir -p "${ROOT}/reports"

# The delivered kernel is single-threaded; -j1 keeps verification deterministic.
OMP_NUM_THREADS=1 MKL_NUM_THREADS=1 "${CMAKE_BIN}" -S "${ROOT}" -B "${BUILD_DIR}" \
    -DCMAKE_BUILD_TYPE=Release
OMP_NUM_THREADS=1 MKL_NUM_THREADS=1 "${CMAKE_BIN}" --build "${BUILD_DIR}" -j1
OMP_NUM_THREADS=1 MKL_NUM_THREADS=1 "${CTEST_BIN}" --test-dir "${BUILD_DIR}" --output-on-failure

OMP_NUM_THREADS=1 MKL_NUM_THREADS=1 \
    "${BUILD_DIR}/sparse_lp_benchmark" --json "${ROOT}/reports/benchmark-report.json"

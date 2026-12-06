#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build}"
CXX_COMPILER="${CXX:-clang++}"
CMAKE_BIN="${CMAKE:-cmake}"
CTEST_BIN="${CTEST:-ctest}"

"${CMAKE_BIN}" -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_COMPILER="${CXX_COMPILER}"

"${CMAKE_BIN}" --build "${BUILD_DIR}" --parallel

"${CTEST_BIN}" --test-dir "${BUILD_DIR}" --output-on-failure

printf '\nBuild and tests completed successfully.\n'

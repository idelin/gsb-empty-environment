#!/usr/bin/env bash
# Configure, build with the strict C++17 flags, and run all CTest suites.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${ROOT}/build"

CMAKE_BIN="${CMAKE:-cmake}"
CTEST_BIN="${CTEST:-ctest}"

"${CMAKE_BIN}" -S "${ROOT}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
"${CMAKE_BIN}" --build "${BUILD_DIR}" --parallel "$(nproc)"
"${CTEST_BIN}" --test-dir "${BUILD_DIR}" --output-on-failure "$@"

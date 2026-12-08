#!/usr/bin/env bash
# Configure, build, run correctness tests and the performance target check.
# Usage: scripts/verify.sh [cmake-args...]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${ROOT}/build"
CMAKE_BIN="${CMAKE:-cmake}"
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 8)"

"${CMAKE_BIN}" -S "${ROOT}" -B "${BUILD}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DGSB_NATIVE_ARCH=ON \
    "$@"
"${CMAKE_BIN}" --build "${BUILD}" --parallel "${JOBS}"
ctest --test-dir "${BUILD}" --output-on-failure
"${BUILD}/bin/gsb_bench" --require-target

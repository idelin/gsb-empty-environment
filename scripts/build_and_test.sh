#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# One-shot configure + build + test helper for xfsguard.
# Works on Linux and macOS; on macOS hosts whose xcode-select shims are
# broken it prefers the standalone Command Line Tools toolchain.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"

CMAKE_BIN="$(command -v cmake || true)"
if [[ -z "${CMAKE_BIN}" ]]; then
    echo "error: cmake not found in PATH (CMake >= 3.16 required)" >&2
    exit 2
fi
CTEST_BIN="$(command -v ctest || true)"
if [[ -z "${CTEST_BIN}" ]]; then
    echo "error: ctest not found in PATH (CMake distribution required)" >&2
    exit 2
fi

CXX_COMPILER="${CXX:-}"
if [[ -z "${CXX_COMPILER}" ]]; then
    if [[ -x /Library/Developer/CommandLineTools/usr/bin/clang++ ]]; then
        CXX_COMPILER="/Library/Developer/CommandLineTools/usr/bin/clang++"
    elif command -v clang++ >/dev/null 2>&1; then
        CXX_COMPILER="$(command -v clang++)"
    else
        CXX_COMPILER="$(command -v c++)"
    fi
fi

echo "[build] root= ${ROOT_DIR}"
echo "[build] cmake= ${CMAKE_BIN}"
echo "[build] cxx=   ${CXX_COMPILER}"
echo "[build] dir=   ${BUILD_DIR}"

"${CMAKE_BIN}" -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_COMPILER="${CXX_COMPILER}"

"${CMAKE_BIN}" --build "${BUILD_DIR}" --parallel "${JOBS}"

"${CTEST_BIN}" --test-dir "${BUILD_DIR}" --output-on-failure

echo "[build] OK. Test binary: ${BUILD_DIR}/xfsguard_tests"
echo "[build] CLI:            ${BUILD_DIR}/xfsguard_check <xfs-v5-image>"

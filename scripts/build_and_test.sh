#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# One-command configure + build + test for the DOE mailbox library.
# Works in the task container where the toolchain shims may live in the
# run-local bin directory and the real Apple Command Line Tools in
# /Library/Developer/CommandLineTools/usr/bin.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"

# Prefer a real clang++ if the environment only exposes the xcode-select shim.
CLT_BIN="/Library/Developer/CommandLineTools/usr/bin"
if [[ -d "$CLT_BIN" ]]; then
    export PATH="$CLT_BIN:$PATH"
fi

CXX_BIN="${CXX:-}"
if [[ -z "$CXX_BIN" ]]; then
    if command -v clang++ >/dev/null 2>&1; then
        CXX_BIN="$(command -v clang++)"
    elif [[ -x "$CLT_BIN/clang++" ]]; then
        CXX_BIN="$CLT_BIN/clang++"
    fi
fi

CMAKE_ARGS=(
    -S "$ROOT"
    -B "$BUILD_DIR"
    -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}"
)
if [[ -n "$CXX_BIN" ]]; then
    CMAKE_ARGS+=("-DCMAKE_CXX_COMPILER=$CXX_BIN")
fi
if [[ -x "$CLT_BIN/ar" ]]; then
    CMAKE_ARGS+=("-DCMAKE_AR=$CLT_BIN/ar"
                  "-DCMAKE_RANLIB=$CLT_BIN/ranlib")
fi

cmake "${CMAKE_ARGS[@]}"
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "Build and tests succeeded. Demo binary: $BUILD_DIR/doe_agent_demo"

#!/usr/bin/env bash
# One-shot configure + strict build + test for apkguard.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

CXX_BIN="${CXX:-clang++}"
BUILD_DIR="${BUILD_DIR:-build}"

cmake -S . -B "$BUILD_DIR" -DCMAKE_CXX_COMPILER="$CXX_BIN"
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo
echo "Build and tests OK. Binaries:"
echo "  $BUILD_DIR/apkguard_tests"
echo "  $BUILD_DIR/apkguard_cli"

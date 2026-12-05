#!/usr/bin/env bash
# Zero-dependency direct build for macOS Clang C++17 (also works with g++).
# Builds the unit test binary and the demo, then runs the tests.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

CXX_BIN="${CXX:-clang++}"
BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build-direct}"
mkdir -p "$BUILD_DIR"

WARNINGS="-Wall -Wextra -Wpedantic"
STD="-std=c++17"
INCLUDES="-I$SCRIPT_DIR/include"
SOURCES="$SCRIPT_DIR/src/sha256.cpp $SCRIPT_DIR/src/tesla.cpp"

echo "== Compiling unit tests with $CXX_BIN =="
"$CXX_BIN" $STD -O2 $WARNINGS $INCLUDES \
    $SOURCES "$SCRIPT_DIR/tests/test_tesla.cpp" \
    -o "$BUILD_DIR/tesla_tests"

echo "== Compiling demo =="
"$CXX_BIN" $STD -O2 $WARNINGS $INCLUDES \
    $SOURCES "$SCRIPT_DIR/examples/demo.cpp" \
    -o "$BUILD_DIR/tesla_demo"

echo "== Running unit tests =="
"$BUILD_DIR/tesla_tests"

echo "== Running demo =="
"$BUILD_DIR/tesla_demo"

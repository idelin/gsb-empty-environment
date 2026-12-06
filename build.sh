#!/bin/sh
# Convenience build + test entry point for the GPON security engine.
# Usage: ./build.sh [build-dir]   (default: build)
#
# The project itself is plain CMake + C++17 and can always be built with:
#   cmake -S . -B build && cmake --build build -j && ctest --test-dir build
# This wrapper additionally prefers the real Command Line Tools bin dir on
# macOS so that `ar`/`ranlib` do not resolve to the xcode-select shims when
# no active Xcode developer directory is configured.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BUILD_DIR=${1:-${BUILD_DIR:-"$ROOT/build"}}
BUILD_TYPE=${BUILD_TYPE:-Release}

if [ -d /Library/Developer/CommandLineTools/usr/bin ]; then
    PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"
    export PATH
fi

CMAKE_BIN=${CMAKE:-cmake}
if ! command -v "$CMAKE_BIN" >/dev/null 2>&1; then
    echo "error: cmake not found on PATH" >&2
    exit 127
fi

CXX_BIN=${CXX:-}
CXX_ARGS=""
if [ -n "$CXX_BIN" ]; then
    CXX_ARGS="-DCMAKE_CXX_COMPILER=$CXX_BIN"
fi

echo "== Configuring ($BUILD_TYPE) into $BUILD_DIR =="
"$CMAKE_BIN" -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE" $CXX_ARGS

echo "== Building =="
"$CMAKE_BIN" --build "$BUILD_DIR" --parallel

echo "== Running tests (ctest) =="
CTEST_BIN=${CTEST:-ctest}
if ! command -v "$CTEST_BIN" >/dev/null 2>&1; then
    CTEST_BIN="$CMAKE_BIN"
    "$CTEST_BIN" --test-dir "$BUILD_DIR"
else
    "$CTEST_BIN" --test-dir "$BUILD_DIR" --output-on-failure
fi

echo "== Done. Binaries: $BUILD_DIR/gpon_security_tests, $BUILD_DIR/gpon_security_demo =="

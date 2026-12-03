#!/bin/sh
# Reproducible build + test entry point for rme_gpt.
#
# Usage: scripts/build.sh [build-dir] [extra cmake args...]
# Default build dir: build
#
# On minimal macOS Command Line Tools setups the /usr/bin/ar xcode-select
# shim can fail; the project CMake already prefers the CLT archiver, and this
# script additionally puts the CLT binary directory first on PATH.
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
BUILD_DIR=${1:-build}
shift || true

if [ "$(uname -s)" = "Darwin" ] && [ -d /Library/Developer/CommandLineTools/usr/bin ]; then
    export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"
fi

cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$BUILD_DIR" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo
echo "Build and tests succeeded. Artifacts in: $BUILD_DIR"
echo "  library : $BUILD_DIR/librme_gpt.a"
echo "  cli     : $BUILD_DIR/rme_gpt_check"
echo "  example : $BUILD_DIR/firmware_monitor_example"

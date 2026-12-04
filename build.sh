#!/bin/sh
# One-shot build + test entry point for the spirv_audit library.
# Usage: ./build.sh [extra ctest args...]
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BUILD_DIR="$ROOT/build"

# Make the real Command Line Tools binaries (ar/ranlib/...) take precedence
# over the /usr/bin xcode-select shims on restricted macOS images.
CLT_BIN="/Library/Developer/CommandLineTools/usr/bin"
if [ -x "$CLT_BIN/ar" ]; then
    export PATH="$CLT_BIN:$PATH"
    export DEVELOPER_DIR="/Library/Developer/CommandLineTools"
fi

CMAKE="${CMAKE:-cmake}"
CTEST="${CTEST:-ctest}"

"$CMAKE" -S "$ROOT" -B "$BUILD_DIR"
"$CMAKE" --build "$BUILD_DIR" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
"$CTEST" --test-dir "$BUILD_DIR" --output-on-failure "$@"

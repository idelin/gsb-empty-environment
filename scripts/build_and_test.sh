#!/usr/bin/env bash
# Convenience entry point: configure, build, run CTest and regenerate samples.
# Usage: scripts/build_and_test.sh [build-dir] [cmake-args...]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="${1:-$ROOT_DIR/build}"
shift || true

# On sandboxed macOS shells the /usr/bin ar/ranlib shims may be unusable;
# prefer the real Command Line Tools binutils when available.
if [[ -d /Library/Developer/CommandLineTools/usr/bin ]]; then
    export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"
fi

cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$BUILD_DIR" -j
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo
echo "OK. Binaries:"
echo "  $BUILD_DIR/lmdb-audit <data.mdb>"
echo "  $BUILD_DIR/lmdb-make-samples $ROOT_DIR/samples"

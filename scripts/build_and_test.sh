#!/usr/bin/env bash
# One-command configure + strict build + unit tests for pdfsec.
#
# The library and tests are compiled with exactly:
#   -std=c++17 -Wall -Wextra -Wconversion -Werror
# and must compile with zero warnings.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${PDFSEC_BUILD_DIR:-$ROOT/build}"

# On some macOS harnesses /usr/bin/ar is an xcode-select shim; prefer the
# real Command Line Tools binutils when the tree is present.
if [[ -d /Library/Developer/CommandLineTools/usr/bin ]]; then
  export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"
fi

# The task harness ships a toolchain symlink directory next to the workspace.
HARNESS_BIN="$ROOT/../run-1/gsb-single-dq_w1r02/bin"
if [[ -d "$HARNESS_BIN" ]]; then
  export PATH="$HARNESS_BIN:$PATH"
fi

CXX_COMPILER_ARGS=()
if command -v clang++ >/dev/null 2>&1; then
  CXX_COMPILER_ARGS=(-DCMAKE_CXX_COMPILER=clang++)
fi

echo "==> Configuring pdfsec in $BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
      "${CXX_COMPILER_ARGS[@]}"

echo "==> Building (strict warnings as errors)"
cmake --build "$BUILD_DIR" -- -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"

echo "==> Running unit tests (ctest)"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> Done. CLI: $BUILD_DIR/pdfsec_cli verify <pdf-file>"

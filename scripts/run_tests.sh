#!/usr/bin/env bash
# Configure, build and test the peauth library with the mandated strict flags.
# Usage: scripts/run_tests.sh [extra ctest args...]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"

# Prefer the toolchain bundled with this task environment when the default
# clang is the broken xcode-select shim.
BUNDLED_BIN="${SCRIPT_DIR}/../../run-1/gsb-single-bxswvn0d/bin"
if [[ -x "${BUNDLED_BIN}/clang++" ]]; then
    export PATH="${BUNDLED_BIN}:${PATH}"
fi
if [[ -d "/Library/Developer/CommandLineTools/usr/bin" ]]; then
    export PATH="/Library/Developer/CommandLineTools/usr/bin:${PATH}"
fi

cxx_compiler="$(command -v clang++ || command -v c++ || true)"
echo "Using C++ compiler: ${cxx_compiler:-<not found>}"
clang++ --version | head -n 1

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_DIR}" --parallel
ctest --test-dir "${BUILD_DIR}" --output-on-failure "$@"

echo
echo "Build and tests succeeded. Binaries:"
echo "  ${BUILD_DIR}/peauth_tests"
echo "  ${BUILD_DIR}/pe_verify"

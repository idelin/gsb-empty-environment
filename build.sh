#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build}"
GENERATOR_ARGS=""

if command -v ninja >/dev/null 2>&1; then
    GENERATOR_ARGS="-G Ninja"
fi

TOOL_ARGS=""
CLT_AR="/Library/Developer/CommandLineTools/usr/bin/ar"
CLT_RANLIB="/Library/Developer/CommandLineTools/usr/bin/ranlib"
if [[ -x "${CLT_AR}" && -x "${CLT_RANLIB}" ]]; then
    TOOL_ARGS="-DCMAKE_AR=${CLT_AR} -DCMAKE_RANLIB=${CLT_RANLIB}"
fi

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    -DCMAKE_BUILD_TYPE=Release \
    ${GENERATOR_ARGS} \
    ${TOOL_ARGS}

cmake --build "${BUILD_DIR}" --parallel "$(
    if command -v sysctl >/dev/null 2>&1; then
        sysctl -n hw.ncpu 2>/dev/null || printf '4'
    else
        printf '4'
    fi
)"

ctest --test-dir "${BUILD_DIR}" --output-on-failure

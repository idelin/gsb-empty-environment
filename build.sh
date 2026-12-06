#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${SCRIPT_DIR}/build}"
BUILD_TYPE="${BUILD_TYPE:-Release}"

CMAKE_CONFIGURE_ARGS=(
    -S "${SCRIPT_DIR}"
    -B "${BUILD_DIR}"
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
)

if [[ "$(uname -s)" == "Darwin" && -x "/Library/Developer/CommandLineTools/usr/bin/ar" ]]; then
    CMAKE_CONFIGURE_ARGS+=(
        -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar
        -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
    )
fi

cmake "${CMAKE_CONFIGURE_ARGS[@]}"
cmake --build "${BUILD_DIR}" --parallel
(cd "${BUILD_DIR}" && ctest --output-on-failure)

printf '\nBuild and tests succeeded: %s\n' "${BUILD_DIR}"

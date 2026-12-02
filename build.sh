#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${1:-build}"
extra_args=()

if [[ -x /Library/Developer/CommandLineTools/usr/bin/clang++ ]]; then
    extra_args+=(
        "-DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++"
        "-DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar"
        "-DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib"
    )
elif [[ -n "${CXX:-}" ]]; then
    extra_args+=("-DCMAKE_CXX_COMPILER=${CXX}")
fi

cmake -S "${root}" -B "${root}/${build_dir}" \
    -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}" "${extra_args[@]}"
cmake --build "${root}/${build_dir}" --parallel
ctest --test-dir "${root}/${build_dir}" --output-on-failure

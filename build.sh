#!/usr/bin/env bash
set -euo pipefail

root_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ $# -gt 0 ]]; then
  build_dir="$1"
else
  build_dir="${TMPDIR:-${root_dir}/build}/xcoff64-admission-build"
fi

cmake_args=(-S "${root_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release)

# Some stripped macOS environments expose /usr/bin/ar as an xcrun shim even
# though the CommandLineTools copy is directly usable.
clt_dir="/Library/Developer/CommandLineTools/usr/bin"
if [[ -x "${clt_dir}/ar" ]]; then
  cmake_args+=("-DCMAKE_AR=${clt_dir}/ar")
fi
if [[ -x "${clt_dir}/ranlib" ]]; then
  cmake_args+=("-DCMAKE_RANLIB=${clt_dir}/ranlib")
fi

cmake "${cmake_args[@]}"
cmake --build "${build_dir}" --parallel
ctest --test-dir "${build_dir}" --output-on-failure

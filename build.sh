#!/usr/bin/env sh
set -eu

source_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_dir=${1:-"$source_dir/build"}

cmake_args=""
for tools in /Library/Developer/CommandLineTools/usr/bin /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin; do
    if [ -x "$tools/ar" ] && [ -x "$tools/ranlib" ]; then
        cmake_args="-DCMAKE_AR=$tools/ar -DCMAKE_RANLIB=$tools/ranlib"
        break
    fi
done
if [ -z "$cmake_args" ] && command -v llvm-ar >/dev/null 2>&1 && command -v llvm-ranlib >/dev/null 2>&1; then
    cmake_args="-DCMAKE_AR=$(command -v llvm-ar) -DCMAKE_RANLIB=$(command -v llvm-ranlib)"
fi

# shellcheck disable=SC2086
cmake -S "$source_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Release $cmake_args
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure

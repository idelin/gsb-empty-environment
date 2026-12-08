#!/usr/bin/env bash
# Configure, build, run CTest and the example for gsb::SlidingWindowStats.
# Works with a normal system C++20 toolchain and with the managed GSB
# toolchain shipped under run-1/gsb-single-*/bin.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

for tool_dir in \
  "$ROOT"/../run-1/gsb-single-*/bin \
  /Library/Developer/CommandLineTools/usr/bin ; do
  if [ -d "$tool_dir" ]; then
    PATH="$tool_dir:$PATH"
  fi
done
export PATH

JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 8)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"

echo "[run_checks] compiler: $(command -v clang++ || command -v c++ || command -v g++)"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j"$JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure
"$BUILD_DIR/gsb_example"
echo "[run_checks] ALL CHECKS PASSED"

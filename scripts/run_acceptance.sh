#!/usr/bin/env bash
# Build the release benchmark and run the 10M-op acceptance gate:
#   * amortized mixed-operation latency <= 180 ns/op
#   * >= 40x speedup versus per-query slice + std::sort baseline
# The program exits non-zero if a performance gate or correctness check fails.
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

cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" --target gsb_bench -j"$JOBS"

cd "$ROOT"
"$BUILD_DIR/gsb_bench" --full "$@"

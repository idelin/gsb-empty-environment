#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-default}"
N="${N:-300000}"
JOBS="${JOBS:-4}"

cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" --parallel "$JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure

for mode in random planar cluster filament duplicate all-duplicate scale offset; do
  "$BUILD_DIR/emst_bench" --n "$N" --mode "$mode" --validate
done

# Independent grid-candidate cross-check for the uniform 3D distribution.
# G=96/R=2 is a convergence setting for this generator; it is not the main
# component and can use substantially more memory than emst.
"$BUILD_DIR/emst_grid_baseline" --n "$N" --mode random \
  --grid-dim 96 --radius 2

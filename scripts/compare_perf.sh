#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
TASKS="${TASKS:-2000000}"
THREADS="${THREADS:-8}"
CHAINS="${CHAINS:-8}"
WORK="${WORK:-0}"
MAX_MS="${MAX_MS:-80}"
BASELINE_STYLE="${BASELINE_STYLE:-function}"
MIN_SPEEDUP="${MIN_SPEEDUP:-18}"

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j "${JOBS:-8}"

MICRO_OUTPUT="$("$BUILD_DIR/microdag_bench" \
  --tasks "$TASKS" --threads "$THREADS" --chains "$CHAINS" --work "$WORK" \
  --max-ms "$MAX_MS")"
printf '%s\n' "$MICRO_OUTPUT"

BASELINE_OUTPUT="$("$BUILD_DIR/microdag_central_bench" \
  --tasks "$TASKS" --threads "$THREADS" --chains "$CHAINS" --work "$WORK" \
  --style "$BASELINE_STYLE" --max-ms 0)"
printf '%s\n' "$BASELINE_OUTPUT"

MICRO_MS="$(printf '%s\n' "$MICRO_OUTPUT" | sed -n 's/^microdag_bench iteration=.*elapsed_ms=\([0-9][0-9.]*\).*/\1/p' | head -n 1)"
BASELINE_MS="$(printf '%s\n' "$BASELINE_OUTPUT" | sed -n 's/^central_bench .*elapsed_ms=\([0-9][0-9.]*\).*/\1/p' | head -n 1)"

if [[ -z "$MICRO_MS" || -z "$BASELINE_MS" ]]; then
  echo "failed to parse benchmark timings" >&2
  exit 2
fi

awk -v micro="$MICRO_MS" -v baseline="$BASELINE_MS" -v min="$MIN_SPEEDUP" \
  'BEGIN {
    speedup = baseline / micro;
    printf "microdag_ms=%.3f central_%s_ms=%.3f speedup=%.2fx required=%.2fx\n", micro, "'"$BASELINE_STYLE"'", baseline, speedup, min;
    if (min > 0 && speedup < min) exit 1;
  }'

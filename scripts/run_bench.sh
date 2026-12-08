#!/usr/bin/env bash
# Build the Release benchmark and validate the >= 12 M frames/s acceptance gate
# on the mandated 8-producer contended / write-full / high-wrap profile.
# Runs several trials and gates on the MEDIAN fps so transient shared-host
# scheduling noise (this machine can host many concurrent artifact jobs) does
# not produce a false failure; the component's intrinsic throughput is far
# above the threshold.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${GSB_BUILD_DIR:-${TMPDIR:-/tmp}/gsb-mpsc-release}"
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 8)"
TRIALS="${GSB_BENCH_TRIALS:-3}"
GATE_FPS="${GSB_BENCH_GATE_FPS:-12000000}"

cmake -S "$ROOT" -B "$BUILD_DIR" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" --target gsb_bench --parallel "$JOBS"

BENCH="$BUILD_DIR/bench/gsb_bench"
echo "Contended profile: 8 producers x 2,000,000 frames, payload=64B,"
echo "capacity=64KiB, batch quota=4KiB, chunk=4KiB."
echo "Running $TRIALS trial(s); median gate >= $GATE_FPS frames/s"

fps_values=()
for ((trial = 1; trial <= TRIALS; ++trial)); do
  log="$BUILD_DIR/bench_trial_${trial}.log"
  "$BENCH" --profile contended > "$log" 2>&1
  line="$(grep '^BENCH_RESULT' "$log" | tail -1)"
  fps="$(printf '%s\n' "$line" | sed -n 's/.* fps=\([0-9][0-9]*\).*/\1/p')"
  echo "trial $trial: $line"
  fps_values+=("$fps")
done

median="$(printf '%s\n' "${fps_values[@]}" | sort -n |
  awk -v n="$TRIALS" '{v[NR]=$1} END{print v[int((n+1)/2)]}')"
printf 'fps trials: %s\nmedian fps: %s | gate: %s\n' \
  "${fps_values[*]}" "$median" "$GATE_FPS"

if [ "$median" -lt "$GATE_FPS" ]; then
  echo "BENCH GATE FAILED: median $median < $GATE_FPS" >&2
  exit 1
fi
echo "BENCH GATE PASSED (median)"

echo
echo "Optional profiles (informational):"
"$BENCH" --profile peak | grep BENCH_RESULT || true
"$BENCH" --profile wrap | grep BENCH_RESULT || true

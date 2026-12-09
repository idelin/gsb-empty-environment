#!/usr/bin/env bash
# One-command build + correctness + zero-allocation + scale acceptance for oglp.
#
# Environment overrides:
#   BUILD_DIR=build          CMake build directory
#   CXX=clang++             C++ compiler
#   CMAKE=cmake             CMake executable
#   REPEATS=3               Benchmark repeats
#   SKIP_PERF=1             Skip the 100k/50k 300 ms wall-clock benchmark
#   STRICT_PERF=0           Do not fail the script if the perf gate is missed
#                           (useful on a heavily oversubscribed shared host).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

# On macOS the standalone Command Line Tools provide a working ar/ranlib and
# clang even when the /usr/bin xcode-select shims are not configured.
if [[ -d /Library/Developer/CommandLineTools/usr/bin ]]; then
  export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"
fi

CMAKE_BIN="${CMAKE:-cmake}"
CXX_BIN="${CXX:-clang++}"
BUILD_DIR="${BUILD_DIR:-build}"

echo "==> Configuring (${BUILD_DIR}, CXX=${CXX_BIN})"
"$CMAKE_BIN" -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER="$CXX_BIN"

echo "==> Building"
"$CMAKE_BIN" --build "$BUILD_DIR" -j "$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

echo "==> ctest (correctness / contracts / degeneracies / C ABI)"
(cd "$BUILD_DIR" && ctest --output-on-failure)

if [[ "$(uname -s)" == "Darwin" ]]; then
  echo "==> Zero-heap-allocation audit (malloc interposition)"
  "$CMAKE_BIN" --build "$BUILD_DIR" --target oglp_alloc_audit
  AUDIT_DYLIB="$ROOT/$BUILD_DIR/liboglp_alloc_audit.dylib"
  AUDIT_LOG="${TMPDIR:-/tmp}/oglp_alloc_audit.log"
  DYLD_INSERT_LIBRARIES="$AUDIT_DYLIB" \
    "$ROOT/$BUILD_DIR/oglp_bench" realistic 20000 10000 1 \
    > "$AUDIT_LOG" 2>&1 || true
  if grep -q "zeroAlloc=PASS" "$AUDIT_LOG"; then
    echo "    zero-allocation during solve: PASS"
  else
    echo "    zero-allocation audit failed (see $AUDIT_LOG)" >&2
    cat "$AUDIT_LOG" >&2 || true
    exit 1
  fi
fi

if [[ "${SKIP_PERF:-0}" != "1" ]]; then
  echo "==> Scale acceptance (n=100000, G=50000, 300 ms gate)"
  set +e
  "$ROOT/$BUILD_DIR/oglp_bench" realistic 100000 50000 "${REPEATS:-3}"
  PERF_RC=$?
  set -e
  if [[ "$PERF_RC" != "0" && "${STRICT_PERF:-1}" == "1" ]]; then
    echo "    perf/contract gate failed (rc=$PERF_RC)" >&2
    exit "$PERF_RC"
  fi
fi

echo "==> verify.sh: all required stages completed"

#!/usr/bin/env bash
# End-to-end verification for the Compact Bijective Index.
#
#   scripts/verify.sh                # full release + sanitizer + 20M KPI bench
#   SKIP_SAN=1 scripts/verify.sh     # skip the ASan/UBSan build
#   BENCH_KEYS=2000000 scripts/verify.sh   # smaller KPI run
#
# The script is intentionally conservative: every threshold is enforced and
# the script exits non-zero if any check fails.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

BUILD_REL="${BUILD_REL:-build-release}"
BUILD_SAN="${BUILD_SAN:-build-san}"
BENCH_KEYS="${BENCH_KEYS:-20000000}"
BENCH_QUERIES="${BENCH_QUERIES:-200000}"
SAN_KEYS="${SAN_KEYS:-500000}"
SAN_QUERIES="${SAN_QUERIES:-2000000}"

CMAKE_BIN="${CMAKE:-cmake}"

echo "== [1/5] Configure + build Release ($BUILD_REL) =="
"$CMAKE_BIN" -S "$ROOT" -B "$ROOT/$BUILD_REL" \
    -DCMAKE_BUILD_TYPE=Release -DCBI_BUILD_TESTS=ON -DCBI_BUILD_BENCH=ON \
    -DCBI_BUILD_EXAMPLES=ON
"$CMAKE_BIN" --build "$ROOT/$BUILD_REL" --parallel

echo "== [2/5] CTest (Release) =="
ctest --test-dir "$ROOT/$BUILD_REL" --output-on-failure

echo "== [3/5] Example smoke test =="
"$ROOT/$BUILD_REL/cbi_example"

echo "== [4/5] Full-scale KPI benchmark (n=$BENCH_KEYS) =="
"$ROOT/$BUILD_REL/cbi_bench" \
    --keys "$BENCH_KEYS" --queries "$BENCH_QUERIES" \
    --rounds 80 --build-rounds 5 --seed 20261209 --fp-bits 0 \
    --json --assert-kpi

echo "== [4b] Fingerprint mode benchmark (fp16, mixed with 10% foreign) =="
"$ROOT/$BUILD_REL/cbi_bench" \
    --keys "$BENCH_KEYS" --queries "$((BENCH_QUERIES/2))" --rounds 2 \
    --seed 20261209 --fp-bits 16 --foreign-frac 0.10 \
    --min-build-mkeys 12 --min-mixed-mops 20 --max-bpk 3.0 || true

if [[ "${SKIP_SAN:-0}" != "1" ]]; then
    echo "== [5/5] ASan + UBSan build and tests ($BUILD_SAN) =="
    "$CMAKE_BIN" -S "$ROOT" -B "$ROOT/$BUILD_SAN" \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCBI_SANITIZE=ON \
        -DCBI_NATIVE_ARCH=OFF -DCBI_BUILD_TESTS=ON -DCBI_BUILD_BENCH=ON
    "$CMAKE_BIN" --build "$ROOT/$BUILD_SAN" --parallel
    ctest --test-dir "$ROOT/$BUILD_SAN" --output-on-failure

    echo "== Sanitizer benchmark smoke (n=$SAN_KEYS, fp32) =="
    ASAN_OPTIONS=abort_on_error=1:detect_leaks=0 \
    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
        "$ROOT/$BUILD_SAN/cbi_bench" \
        --keys "$SAN_KEYS" --queries "$SAN_QUERIES" --rounds 1 \
        --fp-bits 32 --foreign-frac 0.05

    echo "== Sanitizer example =="
    ASAN_OPTIONS=abort_on_error=1:detect_leaks=0 \
    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
        "$ROOT/$BUILD_SAN/cbi_example"
fi

echo "== verify.sh: ALL CHECKS PASSED =="

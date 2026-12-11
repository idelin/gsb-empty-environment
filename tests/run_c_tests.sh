#!/bin/sh
# Build and run all C-level validation without requiring a Python interpreter.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build"
mkdir -p "$BUILD"
CC="${CC:-cc}"
CFLAGS="-O3 -std=c11 -Wall -Wextra"

echo "== functional + reference comparison + speedup =="
$CC $CFLAGS "$ROOT/src/vibramp_core.c" "$ROOT/tests/test_core.c" \
    -o "$BUILD/t_core" -lm
"$BUILD/t_core"

echo "== floating point drift on large DC offset =="
$CC $CFLAGS "$ROOT/src/vibramp_core.c" "$ROOT/tests/test_drift.c" \
    -o "$BUILD/t_drift" -lm
"$BUILD/t_drift"

echo "== high-frequency stress / determinism =="
$CC $CFLAGS "$ROOT/src/vibramp_core.c" "$ROOT/tests/test_stress.c" \
    -o "$BUILD/t_stress" -lm
"$BUILD/t_stress"

echo "== shared library / ctypes ABI smoke test =="
$CC $CFLAGS -fPIC -shared "$ROOT/vibramp/_vibramp_core.c" \
    -o "$BUILD/libvibramp.dylib" -lm 2>/dev/null || \
$CC $CFLAGS -fPIC -shared "$ROOT/vibramp/_vibramp_core.c" \
    -o "$BUILD/libvibramp.so" -lm
LIB="$BUILD/libvibramp.dylib"
[ -f "$LIB" ] || LIB="$BUILD/libvibramp.so"
$CC $CFLAGS "$ROOT/tests/test_dlopen.c" -o "$BUILD/t_dlopen" -ldl
"$BUILD/t_dlopen" "$LIB"

echo "ALL C TESTS PASSED"

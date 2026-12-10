#!/usr/bin/env bash
# Run all local validation for the fastknn deliverable.
# C-level checks do not require Python; the Python/pytest checks need the
# host Python with NumPy (the evaluation environment provides it).
set -eu

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

CLANG="${CC:-clang}"
SYSROOT_FLAG=""
if [[ -d /Library/Developer/CommandLineTools/SDKs/MacOSX26.4.sdk ]]; then
  SYSROOT_FLAG="-isysroot /Library/Developer/CommandLineTools/SDKs/MacOSX26.4.sdk"
fi

echo "== building native library"
bash build_native.sh

echo "== building C test/diagnostic binaries"
$CLANG -O3 -std=c11 -arch arm64 $SYSROOT_FLAG -Inative \
  native/knn_engine.c bench/test_knn.c -framework Accelerate -o bench/test_knn
$CLANG -O2 -std=c11 -arch arm64 $SYSROOT_FLAG bench/abi_test.c -o bench/abi_test

echo "== ABI test (dlopen of shipped dylib)"
./bench/abi_test

echo "== C correctness suite (default BLAS backend)"
./bench/test_knn 0

echo "== C correctness suite (NEON fallback backend)"
FASTKNN_BACKEND=neon ./bench/test_knn 0

if command -v python3 >/dev/null 2>&1; then
  echo "== Python pytest"
  python3 -m pytest tests/ -q
  echo "== Python acceptance quick"
  python3 verify.py --quick
fi

echo "ALL CHECKS DONE"

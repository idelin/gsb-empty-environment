#!/usr/bin/env bash
# Build the fastknn native shared library into fastknn/_libfastknn.dylib
# (macOS arm64+x86_64 universal) or fastknn/_libfastknn.so (Linux).
set -eu

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$ROOT/native/knn_engine.c"

if [[ "$(uname -s)" == "Darwin" ]]; then
  CC_BIN="${CC:-clang}"
  SYSROOT_FLAG=""
  if [[ -d /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk ]]; then
    SYSROOT_FLAG="-isysroot /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"
  elif [[ -d /Library/Developer/CommandLineTools/SDKs/MacOSX26.4.sdk ]]; then
    SYSROOT_FLAG="-isysroot /Library/Developer/CommandLineTools/SDKs/MacOSX26.4.sdk"
  fi
  OUT="$ROOT/fastknn/_libfastknn.dylib"
  "$CC_BIN" -O3 -std=c11 -fPIC -dynamiclib -arch arm64 -arch x86_64 \
    $SYSROOT_FLAG -Wno-deprecated-declarations \
    "$SRC" -framework Accelerate -o "$OUT"
  echo "built $OUT (universal2)"
else
  OUT="$ROOT/fastknn/_libfastknn.so"
  ${CC:-gcc} -O3 -std=c11 -fPIC -shared -Wno-deprecated-declarations \
    "$SRC" -o "$OUT" -lm
  echo "built $OUT"
fi

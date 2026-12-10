#!/usr/bin/env bash
# Build the cosjoin native shared library from the bundled C++17 source.
# Usage: scripts/build_native.sh [extra clang flags...]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="$ROOT/cosjoin/native/cosjoin.cpp"
OUT_DIR="$ROOT/cosjoin/_lib"
mkdir -p "$OUT_DIR"

CXX_BIN="${CXX:-${CC:-clang++}}"
if ! command -v "$CXX_BIN" >/dev/null 2>&1; then
  if [ -x /Library/Developer/CommandLineTools/usr/bin/clang++ ]; then
    CXX_BIN=/Library/Developer/CommandLineTools/usr/bin/clang++
  else
    echo "error: no C++ compiler (set CXX or install clang)" >&2
    exit 1
  fi
fi

case "$(uname -s)" in
  Darwin)
    OUT="$OUT_DIR/libcosjoin.dylib"
    ARCH_FLAGS=(-arch "$(uname -m)")
    ;;
  MINGW*|MSYS*|CYGWIN*)
    OUT="$OUT_DIR/cosjoin.dll"
    ARCH_FLAGS=()
    ;;
  *)
    OUT="$OUT_DIR/libcosjoin.so"
    ARCH_FLAGS=()
    ;;
esac

"$CXX_BIN" -O3 -std=c++17 -fPIC -Wall -Wextra -shared "${ARCH_FLAGS[@]}" \
  "$@" "$SRC" -o "$OUT"
echo "Built $OUT"

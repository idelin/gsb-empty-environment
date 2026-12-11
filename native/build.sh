#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
CXX_BIN="${CXX:-clang++}"

case "$(uname -s)" in
  Darwin)
    AC_LIB="libgsbac.dylib"
    REGEX_LIB="libgsbregex.dylib"
    ;;
  Linux)
    AC_LIB="libgsbac.so"
    REGEX_LIB="libgsbregex.so"
    ;;
  *)
    echo "Unsupported platform: $(uname -s)" >&2
    exit 1
    ;;
esac

"$CXX_BIN" -O3 -std=c++17 -shared -fPIC -Wall -Wextra \
  -o "$SCRIPT_DIR/$AC_LIB" "$SCRIPT_DIR/gsb_ac.cpp"

if command -v go >/dev/null 2>&1; then
  (cd "$SCRIPT_DIR" && go build -buildmode=c-shared -o "$REGEX_LIB" gsb_regex.go)
else
  echo "go not found; using Python re fallback for catastrophic patterns" >&2
fi

echo "built $SCRIPT_DIR/$AC_LIB"
if [[ -f "$SCRIPT_DIR/$REGEX_LIB" ]]; then
  echo "built $SCRIPT_DIR/$REGEX_LIB"
fi

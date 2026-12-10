#!/usr/bin/env bash
# Build the prebuilt native extension into gsb_partition/_gsb_native.so.
# On macOS a universal2 (arm64 + x86_64) bundle is produced; on Linux the
# current architecture shared object is built.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CXX_BIN="${CXX:-clang++}"
OUT="$ROOT/gsb_partition/_gsb_native.so"

SDK_FLAGS=()
if [[ "$(uname -s)" == "Darwin" ]]; then
  if [[ -z "${SDK:-}" ]]; then
    SDK_PATH="$(xcrun --show-sdk-path 2>/dev/null || true)"
  else
    SDK_PATH="$SDK"
  fi
  if [[ -n "$SDK_PATH" && -d "$SDK_PATH" ]]; then
    SDK_FLAGS=(--sysroot "$SDK_PATH")
  fi
  ARCH_FLAGS=(-arch arm64 -arch x86_64)
  LINK_FLAGS=(-bundle -undefined dynamic_lookup)
else
  ARCH_FLAGS=()
  LINK_FLAGS=(-shared -fPIC)
fi

"$CXX_BIN" -std=c++17 -O3 "${ARCH_FLAGS[@]}" "${SDK_FLAGS[@]}" \
  -I"$ROOT/native" \
  "$ROOT/native/gsb_module.cpp" \
  -o "$OUT" "${LINK_FLAGS[@]}"

echo "Built $OUT"

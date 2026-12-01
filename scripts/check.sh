#!/usr/bin/env bash
# One-command verification: strict-flag CMake build + CTest, plus the
# zero-config Makefile build using the exact mandated warning flags.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "==> CMake configure + build (strict flags)"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

echo "==> CTest"
ctest --test-dir build --output-on-failure

echo "==> Standalone Makefile build with -std=c++17 -Wall -Wextra -Wconversion -Werror"
make clean
make test

echo "All verification checks passed."

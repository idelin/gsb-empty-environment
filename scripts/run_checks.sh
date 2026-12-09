#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
ctest --test-dir build --output-on-failure

./build/gsb_cli examples/triangle.txt --json
./build/gsb_bench 2000 10000 16 0 1 3

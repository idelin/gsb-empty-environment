#!/usr/bin/env bash
# One-shot build + test entry point for the MVCC undo-chain/Purge library.
# Uses the mandated strict warning set and the CMake/CTest flow.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

CXX_BIN="${CXX:-g++}"
STRICT_FLAGS="-std=c++17 -Wall -Wextra -Wconversion -Werror"

echo "== [1/3] strict-flag direct build of the test suite =="
# shellcheck disable=SC2086
"${CXX_BIN}" ${STRICT_FLAGS} -Iinclude \
  tests/mvcc_test.cpp src/mvcc_engine.cpp -pthread -o mvcc_tests_strict
./mvcc_tests_strict

echo "== [2/3] CMake build (library + tests + demo) =="
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

echo "== [3/3] CTest and demo =="
ctest --test-dir build --output-on-failure
./build/mvcc_demo

echo "All build and test steps succeeded."

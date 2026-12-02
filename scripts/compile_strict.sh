#!/usr/bin/env bash
# Direct strict-flag build + test run without CMake. Uses the exact flags
# required by the task: -std=c++17 -Wall -Wextra -Wconversion -Werror.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CXX_BIN="${CXX:-clang++}"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-direct}"
mkdir -p "$BUILD_DIR"

echo "== Compiling with $CXX_BIN (strict flags) =="
"$CXX_BIN" -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -I"$ROOT/include" -I"$ROOT/tests" \
    "$ROOT/src/der.cpp" \
    "$ROOT/src/oid.cpp" \
    "$ROOT/src/sid.cpp" \
    "$ROOT/src/certificate.cpp" \
    "$ROOT/src/policy.cpp" \
    "$ROOT/tests/cert_builder.cpp" \
    "$ROOT/tests/test_main.cpp" \
    "$ROOT/tests/test_der.cpp" \
    "$ROOT/tests/test_oid_sid.cpp" \
    "$ROOT/tests/test_certificate.cpp" \
    "$ROOT/tests/test_policy.cpp" \
    -o "$BUILD_DIR/pkinit_tests"

echo "== Running unit tests =="
"$BUILD_DIR/pkinit_tests"

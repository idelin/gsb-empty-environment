#!/usr/bin/env bash
# Direct C++17 build + test runner for environments where CMake/ar setup is
# restricted. Uses only the system C++ compiler and the bundled sources.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT}/build-direct"
mkdir -p "${BUILD_DIR}"

CXX="${CXX:-clang++}"
STD="-std=c++17"
WARN="-Wall -Wextra -Wpedantic -Wshadow"
INC="-I${ROOT}/include"

LIB_SOURCES=(
    "${ROOT}/src/sha256.cpp"
    "${ROOT}/src/checksum.cpp"
    "${ROOT}/src/address.cpp"
    "${ROOT}/src/packet.cpp"
    "${ROOT}/src/auth_tlv.cpp"
    "${ROOT}/src/result.cpp"
    "${ROOT}/src/keychain.cpp"
    "${ROOT}/src/kvalues.cpp"
    "${ROOT}/src/authenticator.cpp"
    "${ROOT}/src/neighbor.cpp"
)

echo "== Building unit tests with ${CXX} =="
"${CXX}" ${STD} -O2 ${WARN} ${INC} \
    "${ROOT}/tests/main.cpp" \
    "${ROOT}/tests/test_crypto.cpp" \
    "${ROOT}/tests/test_wire.cpp" \
    "${ROOT}/tests/test_auth.cpp" \
    "${ROOT}/tests/test_adjacency.cpp" \
    "${LIB_SOURCES[@]}" \
    -o "${BUILD_DIR}/eigrp_tests"

echo "== Building attack demo =="
"${CXX}" ${STD} -O2 ${WARN} ${INC} \
    "${ROOT}/examples/attack_demo.cpp" \
    "${LIB_SOURCES[@]}" \
    -o "${BUILD_DIR}/eigrp_demo"

echo "== Running unit tests =="
"${BUILD_DIR}/eigrp_tests"

echo "== Running attack demo =="
"${BUILD_DIR}/eigrp_demo"

echo "== All direct builds and checks succeeded =="

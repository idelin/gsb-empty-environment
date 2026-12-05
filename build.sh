#!/usr/bin/env bash
# Build the vmdk_audit static library, CLI and self-contained unit tests,
# then run the test suite. C++17 standard library only.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${ROOT}/build"

# On macOS with only Command Line Tools, /usr/bin/{ar,ranlib,clang++,...}
# can be xcode-select shims that fail without Xcode.app. Put the real CLT
# toolchain directory first on PATH when it exists.
CLT_BIN="/Library/Developer/CommandLineTools/usr/bin"
if [[ -d "${CLT_BIN}" ]]; then
  export PATH="${CLT_BIN}:${PATH}"
fi

# Pick a compiler that actually runs (honour $CXX first).
CXX_BIN="${CXX:-}"
candidate_compilers=("${CXX:-}" clang++ c++ g++ \
  "${CLT_BIN}/clang++" /opt/homebrew/bin/clang++ /usr/local/bin/clang++)
if [[ -z "${CXX_BIN}" ]]; then
  for candidate in "${candidate_compilers[@]}"; do
    [[ -z "${candidate}" ]] && continue
    resolved="$(command -v "${candidate}" 2>/dev/null || true)"
    [[ -n "${resolved}" ]] && candidate="${resolved}"
    if [[ -x "${candidate}" ]] && "${candidate}" --version >/dev/null 2>&1; then
      CXX_BIN="${candidate}"
      break
    fi
  done
fi
if [[ -z "${CXX_BIN}" || ! -x "${CXX_BIN}" ]]; then
  resolved_cxx="$(command -v "${CXX_BIN}" 2>/dev/null || true)"
  if [[ -n "${resolved_cxx}" && -x "${resolved_cxx}" ]]; then
    CXX_BIN="${resolved_cxx}"
  fi
fi
if [[ -z "${CXX_BIN}" || ! -x "${CXX_BIN}" ]]; then
  echo "error: no working C++17 compiler found" >&2
  exit 1
fi

# Locate CMake (honour $CMAKE); fall back to PATH and common install paths.
CMAKE_BIN="${CMAKE:-}"
candidate_cmakes=("${CMAKE:-}" cmake /opt/homebrew/bin/cmake /usr/local/bin/cmake \
  /opt/homebrew/Cellar/cmake/*/bin/cmake)
if [[ -z "${CMAKE_BIN}" ]]; then
  for candidate in "${candidate_cmakes[@]}"; do
    [[ -z "${candidate}" ]] && continue
    # Glob patterns may stay literal when unmatched.
    if [[ "${candidate}" == *'*'* ]]; then
      for expanded in ${candidate}; do
        if [[ -x "${expanded}" ]]; then CMAKE_BIN="${expanded}"; break; fi
      done
    else
      resolved="$(command -v "${candidate}" 2>/dev/null || true)"
      [[ -n "${resolved}" ]] && candidate="${resolved}"
      if [[ -x "${candidate}" ]]; then CMAKE_BIN="${candidate}"; fi
    fi
    [[ -n "${CMAKE_BIN}" ]] && break
  done
fi
if [[ -z "${CMAKE_BIN}" || ! -x "${CMAKE_BIN}" ]]; then
  resolved_cmake="$(command -v "${CMAKE_BIN}" 2>/dev/null || true)"
  if [[ -n "${resolved_cmake}" && -x "${resolved_cmake}" ]]; then
    CMAKE_BIN="${resolved_cmake}"
  fi
fi
if [[ -z "${CMAKE_BIN}" || ! -x "${CMAKE_BIN}" ]]; then
  echo "error: cmake not found (set CMAKE=/path/to/cmake)" >&2
  exit 1
fi

CTEST_BIN="$(dirname "${CMAKE_BIN}")/ctest"
if [[ ! -x "${CTEST_BIN}" ]]; then
  CTEST_BIN="$(command -v ctest 2>/dev/null || true)"
fi

AR_BIN="$(command -v ar 2>/dev/null || true)"
RANLIB_BIN="$(command -v ranlib 2>/dev/null || true)"

echo "==> compiler: ${CXX_BIN} ($("${CXX_BIN}" --version 2>/dev/null | head -n 1 || true))"
echo "==> cmake:    ${CMAKE_BIN} ($("${CMAKE_BIN}" --version | head -n 1))"
if [[ -n "${AR_BIN}" ]]; then echo "==> archiver: ${AR_BIN}"; fi

CMAKE_ARGS=(-S "${ROOT}" -B "${BUILD_DIR}"
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_CXX_COMPILER="${CXX_BIN}")
if [[ -n "${AR_BIN}" ]]; then
  CMAKE_ARGS+=(-DCMAKE_AR="${AR_BIN}")
fi
if [[ -n "${RANLIB_BIN}" ]]; then
  CMAKE_ARGS+=(-DCMAKE_RANLIB="${RANLIB_BIN}")
fi

"${CMAKE_BIN}" "${CMAKE_ARGS[@]}"
"${CMAKE_BIN}" --build "${BUILD_DIR}" --parallel

echo
echo "==> running unit tests (direct binary)"
"${BUILD_DIR}/vmdk_tests"

echo
echo "==> running ctest"
if [[ -n "${CTEST_BIN}" && "$(basename "${CTEST_BIN}")" == "ctest" ]]; then
  "${CTEST_BIN}" --test-dir "${BUILD_DIR}" --output-on-failure
else
  "${CMAKE_BIN}" --build "${BUILD_DIR}" --target test
fi

echo
echo "==> build and tests succeeded"
echo "    library : ${BUILD_DIR}/libvmdk_audit.a"
echo "    cli     : ${BUILD_DIR}/vmdk_audit_cli <image.vmdk> [--json]"
echo "    tests   : ${BUILD_DIR}/vmdk_tests [--dump <dir>]"

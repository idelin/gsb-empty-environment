#!/usr/bin/env bash
#
# Zero-config build + test entry point for the ufs2_audit C++17 library.
# Requires only a C++17 compiler and CMake (the project also ships a plain
# Makefile: `make && make test`).
#
# Environment overrides:
#   BUILD_DIR  build directory (default: ./build)
#   CMAKE      cmake binary (default: cmake from PATH)
#   SKIP_TESTS=1  build only, do not run ctest

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# On macOS the /usr/bin/ar and /usr/bin/git shims require an active Xcode/CLT
# developer directory; in headless sandboxes xcode-select may be unset even
# though the Command Line Tools themselves are installed. Prepend the real
# CLT toolchain directory so ar/ranlib and friends resolve directly.
if [[ -d /Library/Developer/CommandLineTools/usr/bin ]]; then
    case ":$PATH:" in
        *":/Library/Developer/CommandLineTools/usr/bin:"*) ;;
        *) export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH" ;;
    esac
fi

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
CMAKE_BIN="${CMAKE:-cmake}"

if ! command -v "$CMAKE_BIN" >/dev/null 2>&1; then
    echo "error: cmake not found in PATH; install CMake or use 'make && make test'" >&2
    exit 2
fi

# Pin ar/ranlib to the ones resolvable on PATH; on headless macOS this avoids
# the /usr/bin/ar xcode-select shim when the active developer directory is
# unset but the Command Line Tools are installed.
AR_ARGS=()
AR_BIN="$(command -v ar || true)"
RANLIB_BIN="$(command -v ranlib || true)"
if [[ -n "$AR_BIN" ]]; then
    AR_ARGS+=("-DCMAKE_AR=$AR_BIN")
fi
if [[ -n "$RANLIB_BIN" ]]; then
    AR_ARGS+=("-DCMAKE_RANLIB=$RANLIB_BIN")
fi

echo "==> Configuring with $CMAKE_BIN (build dir: $BUILD_DIR)"
"$CMAKE_BIN" -S "$SCRIPT_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    "${AR_ARGS[@]}"

echo "==> Building"
"$CMAKE_BIN" --build "$BUILD_DIR" --parallel "$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

if [[ "${SKIP_TESTS:-0}" != "1" ]]; then
    echo "==> Running tests (ctest)"
    ctest --test-dir "$BUILD_DIR" --output-on-failure
fi

echo "==> Done. CLI: $BUILD_DIR/ufs2_audit_cli <image.img> [--json]"

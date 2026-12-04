#!/usr/bin/env bash
# One-command validation: configure with the strict warning flags, build the
# library + tests + CLI, run CTest (including the real-mount boundary test in
# a private namespace when available), and smoke-test the CLI.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"

echo "==> Configuring CMake ($BUILD_DIR)"
cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug

echo "==> Building (strict -Wall -Wextra -Wconversion -Werror)"
cmake --build "$BUILD_DIR" -j"$(nproc)"

echo "==> Running CTest"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> CLI smoke test"
SMOKE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/ss_cli_smoke_XXXXXX")"
trap 'rm -rf "$SMOKE_DIR"' EXIT
mkdir -p "$SMOKE_DIR/tree/dir"
echo "hello snapshot" > "$SMOKE_DIR/tree/a.txt"
ln "$SMOKE_DIR/tree/a.txt" "$SMOKE_DIR/tree/dir/a-link.txt"
ln -s /etc/hosts "$SMOKE_DIR/tree/escape-link"
"$BUILD_DIR/ss_scan_cli" "$SMOKE_DIR/tree" --show-links --show-audit \
    | grep -q "hardlink_sets=1"
"$BUILD_DIR/ss_scan_cli" "$SMOKE_DIR/tree" --mountinfo >/dev/null
echo "CLI smoke OK"

echo "==> All validation steps passed"

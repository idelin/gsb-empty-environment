#!/usr/bin/env bash
# Build the mc_dtw C extension in-place. Usage: ./build.sh [python-executable]
set -euo pipefail
PYTHON_BIN="${1:-python3}"
cd "$(dirname "$0")"
"$PYTHON_BIN" setup.py build_ext --inplace
echo "Built mc_dtw._native in-place."

#!/bin/sh
# One-command verification: builds the native core if needed and runs the
# stdlib-only correctness + 10M performance/memory gate.
set -e
cd "$(dirname "$0")"
PY="${PYTHON:-python3}"
exec "$PY" check.py "$@"

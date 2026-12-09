#!/bin/sh
# End-to-end smoke test for the gsb_cli against checked-in fixtures.
set -u

CLI="$1"
DATA="$2"
failures=0
TMP="${TMPDIR:-/tmp}"
OUT="$TMP/gsb_cli_smoke_out.$$"
ERR="$TMP/gsb_cli_smoke_err.$$"

check() {
  description="$1"
  shift
  if "$@" >"$OUT" 2>"$ERR"; then
    if grep -q "$EXPECT" "$OUT"; then
      echo "ok: $description"
    else
      echo "FAIL: $description (expected '$EXPECT' in output)"
      cat "$OUT"
      failures=$((failures + 1))
    fi
  else
    echo "FAIL: $description (command exited non-zero)"
    cat "$ERR"
    failures=$((failures + 1))
  fi
}

check_fail() {
  description="$1"
  shift
  if "$@" >"$OUT" 2>"$ERR"; then
    echo "FAIL: $description (expected non-zero exit)"
    failures=$((failures + 1))
  else
    echo "ok: $description"
  fi
}

EXPECT="NEGATIVE_CYCLE len=3 weight=-2" \
  check "negative cycle witness" "$CLI" negcycle "$DATA/negative_cycle.txt"

EXPECT='"negative_cycle":true' \
  check "negative cycle json" "$CLI" negcycle --json "$DATA/negative_cycle.txt"

EXPECT="NO_NEGATIVE_CYCLE" \
  check "empty graph" "$CLI" negcycle "$DATA/empty_graph.txt"

EXPECT="0 2 FINITE -8" \
  check "dag batch distance" "$CLI" batch "$DATA/clean_dag.txt" \
    "$DATA/sources.txt" "$DATA/targets.txt"

check_fail "out-of-range edge rejected" "$CLI" negcycle "$DATA/out_of_range.txt"

rm -f "$OUT" "$ERR"

if [ "$failures" -ne 0 ]; then
  echo "cli_smoke: $failures failure(s)"
  exit 1
fi
echo "cli_smoke: all checks passed"

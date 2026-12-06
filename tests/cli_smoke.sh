#!/bin/bash
# End-to-end smoke test for cmc_tool against Node-generated RFC-shaped fixtures.
# Usage: cli_smoke.sh <cmc_tool path> <fixtures dir>
set -u

TOOL="$1"
FIX="$2"
KEY="$(tr -d '\r\n' < "$FIX/fixture_key.txt")"
failures=0

check_accept() {
  local name="$1"; shift
  if "$@" >/dev/null 2>&1; then
    echo "cli-smoke: PASS accept $name"
  else
    echo "cli-smoke: FAIL expected acceptance for $name"
    failures=$((failures + 1))
  fi
}

check_reject() {
  local name="$1"; shift
  if "$@" >/dev/null 2>&1; then
    echo "cli-smoke: FAIL expected rejection for $name"
    failures=$((failures + 1))
  else
    echo "cli-smoke: PASS reject $name (exit $?)"
  fi
}

check_accept "valid-request" "$TOOL" verify-request --der "$FIX/request_valid.der" --key "$KEY"
check_accept "valid-response-correlation" "$TOOL" verify-response \
  --request "$FIX/request_valid.der" --response "$FIX/response_valid.der" --key "$KEY"
check_accept "dump-valid" "$TOOL" dump "$FIX/request_valid.der"

check_reject "tampered-identity-proof" "$TOOL" verify-request \
  --der "$FIX/request_tamper_proof.der" --key "$KEY"
check_reject "tampered-pop-witness" "$TOOL" verify-request \
  --der "$FIX/request_tamper_witness.der" --key "$KEY"
check_reject "duplicate-control" "$TOOL" verify-request \
  --der "$FIX/request_dup_control.der" --key "$KEY"
check_reject "indefinite-length" "$TOOL" verify-request \
  --der "$FIX/malformed_indefinite.der" --key "$KEY"
check_reject "out-of-bounds-length" "$TOOL" verify-request \
  --der "$FIX/malformed_oob.der" --key "$KEY"

if [ "$failures" -ne 0 ]; then
  echo "cli-smoke: $failures check(s) failed"
  exit 1
fi
echo "cli-smoke: all checks passed"

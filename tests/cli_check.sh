#!/bin/sh
# End-to-end CLI check used by CTest.
# Usage: cli_check.sh <cli> <policy> <expected_rc> [expected_code] [expected_passed]
set -u

CLI="$1"
POLICY="$2"
EXPECTED_RC="$3"
EXPECTED_CODE="${4:-}"
EXPECTED_PASSED="${5:-}"

OUTPUT=$("$CLI" --json "$POLICY" 2>&1)
RC=$?

if [ "$RC" -ne "$EXPECTED_RC" ]; then
    echo "cli_check: expected exit code $EXPECTED_RC but got $RC for $POLICY"
    echo "$OUTPUT"
    exit 1
fi

if [ -n "$EXPECTED_CODE" ]; then
    if ! printf '%s\n' "$OUTPUT" | grep -q "\"code\": \"$EXPECTED_CODE\""; then
        echo "cli_check: expected finding code $EXPECTED_CODE in report for $POLICY"
        echo "$OUTPUT"
        exit 1
    fi
fi

if [ -n "$EXPECTED_PASSED" ]; then
    if ! printf '%s\n' "$OUTPUT" | grep -q "\"passed\": $EXPECTED_PASSED"; then
        echo "cli_check: expected \"passed\": $EXPECTED_PASSED for $POLICY"
        echo "$OUTPUT"
        exit 1
    fi
fi

echo "cli_check: OK ($POLICY rc=$RC code=$EXPECTED_CODE passed=$EXPECTED_PASSED)"
exit 0

#!/bin/sh
# Black-box checks for the rpmscan CLI against generated fixture files.
# Usage: run_cli_checks.sh <rpmscan_cli_path> <fixtures_dir> [generator_path]
#
# Reads manifest.tsv (name<TAB>expected_code<TAB>verdict<TAB>description)
# and asserts:
#   ok     -> CLI exits 0 and JSON reports "accepted":true with no codes
#   attack -> CLI exits non-zero and JSON contains the expected code name.

set -u

CLI=$1
FIXTURES_DIR=$2
MANIFEST="$FIXTURES_DIR/manifest.tsv"
GENERATOR=${3:-}

if [ ! -x "$CLI" ]; then
    echo "run_cli_checks: CLI not executable: $CLI" >&2
    exit 2
fi
if [ ! -f "$MANIFEST" ]; then
    echo "run_cli_checks: manifest not found: $MANIFEST" >&2
    exit 2
fi

if [ -n "$GENERATOR" ] && [ -x "$GENERATOR" ]; then
    echo "run_cli_checks: regenerating fixtures with $GENERATOR"
    "$GENERATOR" "$FIXTURES_DIR" || {
        echo "run_cli_checks: fixture generation failed" >&2
        exit 1
    }
fi

total=0
failures=0

while IFS='	' read -r name expected verdict description; do
    [ -z "${name:-}" ] && continue
    total=$((total + 1))
    fixture="$FIXTURES_DIR/$name"
    output=$("$CLI" --json "$fixture" 2>&1)
    rc=$?

    if [ "$verdict" = "ok" ]; then
        if [ "$rc" -ne 0 ]; then
            echo "FAIL $name: expected exit 0, got $rc"
            echo "$output" | sed -n '1,8p'
            failures=$((failures + 1))
            continue
        fi
        if ! printf '%s' "$output" | grep -q '"accepted":true'; then
            echo "FAIL $name: JSON does not report accepted:true"
            echo "$output" | sed -n '1,8p'
            failures=$((failures + 1))
            continue
        fi
        if printf '%s' "$output" | grep -q '"code":"'; then
            echo "FAIL $name: accepted sample still reports findings"
            echo "$output" | sed -n '1,8p'
            failures=$((failures + 1))
            continue
        fi
        echo "PASS $name (accepted)"
    else
        if [ "$rc" -eq 0 ]; then
            echo "FAIL $name: expected non-zero exit for attack sample"
            failures=$((failures + 1))
            continue
        fi
        needle="\"code\":\"$expected\""
        if ! printf '%s' "$output" | grep -q "$needle"; then
            echo "FAIL $name: expected finding code $expected"
            echo "$output" | sed -n '1,12p'
            failures=$((failures + 1))
            continue
        fi
        echo "PASS $name ($expected)"
    fi
done < "$MANIFEST"

echo "----------------------------------------------------------------"
echo "CLI fixture checks: $((total - failures))/$total passed"
if [ "$failures" -ne 0 ]; then
    echo "CLI CHECKS FAILED ($failures)"
    exit 1
fi
echo "ALL CLI CHECKS PASSED"
exit 0

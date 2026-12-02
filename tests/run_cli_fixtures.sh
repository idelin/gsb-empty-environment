#!/bin/sh
# End-to-end CLI checks for swf_abc_scan against generated binary fixtures.
#
# Usage: run_cli_fixtures.sh <swf_abc_scan binary> <fixture directory>
# The fixture directory must contain manifest.tsv produced by
# tools/gen_fixtures.py.

set -u

if [ "$#" -ne 2 ]; then
    echo "usage: $0 <cli> <fixture-dir>" >&2
    exit 2
fi

CLI="$1"
FIXTURE_DIR="$2"
MANIFEST="$FIXTURE_DIR/manifest.tsv"
TAB="$(printf '\t')"

if [ ! -x "$CLI" ]; then
    echo "error: CLI not executable: $CLI" >&2
    exit 2
fi
if [ ! -f "$MANIFEST" ]; then
    echo "error: manifest not found: $MANIFEST (run tools/gen_fixtures.py)" >&2
    exit 2
fi

failures=0
count=0

# Input redirection (not a pipeline) keeps the loop in this shell so the
# failure counter propagates to the script exit status.
{
    read -r _header
    while IFS="$TAB" read -r filename mode expected_rc expected_code; do
        [ -z "$filename" ] && continue
        count=$((count + 1))
        mode_arg=""
        if [ "$mode" = "abc" ]; then
            mode_arg="--abc"
        fi

        output=$("$CLI" $mode_arg "$FIXTURE_DIR/$filename" 2>&1)
        actual_rc=$?

        ok=1
        if [ "$actual_rc" != "$expected_rc" ]; then
            ok=0
        fi
        if [ -n "$expected_code" ]; then
            if ! printf '%s\n' "$output" | grep -q "$expected_code"; then
                ok=0
            fi
        fi

        if [ "$ok" -eq 1 ]; then
            echo "PASS cli fixture $filename (rc=$actual_rc)"
        else
            echo "FAIL cli fixture $filename (expected rc=$expected_rc code=$expected_code, actual rc=$actual_rc)"
            printf '%s\n' "$output" | sed 's/^/    /'
            failures=$((failures + 1))
        fi
    done
} < "$MANIFEST"

echo "cli fixtures: $count run, $failures failed"
if [ "$failures" -ne 0 ]; then
    exit 1
fi
exit 0

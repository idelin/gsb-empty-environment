#!/bin/sh
# CLI end-to-end smoke test.  Args: <lmdb-audit binary> <samples directory>
set -u

CLI="$1"
SAMPLE_DIR="$2"
fail=0

for file in "$SAMPLE_DIR"/benign/*.mdb; do
    json=$("$CLI" --json "$file" 2>&1)
    rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "FAIL benign sample expected exit 0: $file (rc=$rc)"
        echo "$json"
        fail=1
        continue
    fi
    case "$json" in
        *'"passed": true'*) ;;
        *) echo "FAIL no passed=true JSON for $file"; echo "$json"; fail=1 ;;
    esac
done

for file in "$SAMPLE_DIR"/malicious/*.mdb; do
    output=$("$CLI" "$file" 2>&1)
    rc=$?
    if [ "$rc" -ne 1 ]; then
        echo "FAIL malicious sample expected exit 1: $file (rc=$rc)"
        echo "$output"
        fail=1
    fi
done

"$CLI" --json "$SAMPLE_DIR/malicious/db_alias.mdb" 2>/dev/null | grep -q DB_ALIAS_FREE_MAIN || {
    echo "FAIL CLI did not report DB_ALIAS_FREE_MAIN"; fail=1; }

"$CLI" --json "$SAMPLE_DIR/malicious/pgno_wrap.mdb" 2>/dev/null | grep -q PGNO_OFFSET_WRAP || {
    echo "FAIL CLI did not report PGNO_OFFSET_WRAP"; fail=1; }

"$CLI" --help >/dev/null 2>&1 || { echo "FAIL --help"; fail=1; }

if [ "$fail" -eq 0 ]; then
    echo "CLI SMOKE PASSED"
fi
exit "$fail"

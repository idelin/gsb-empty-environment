#!/bin/sh
# End-to-end smoke test for spirv_audit_cli against generated fixtures.
# Args: <cli binary> <fixture generator binary> <fixture output directory>
set -u

CLI="$1"
GEN="$2"
OUT="$3"

mkdir -p "$OUT" || exit 2
"$GEN" "$OUT" >/dev/null || { echo "fixture generation failed"; exit 2; }

failures=0

expect_admit() {
    name="$1"
    "$CLI" "$OUT/$name.spv" >/dev/null 2>&1
    code=$?
    if [ "$code" -ne 0 ]; then
        echo "SMOKE FAIL: $name expected admission (exit 0), got $code"
        failures=$((failures + 1))
    else
        echo "SMOKE ok: $name admitted"
    fi
}

expect_reject() {
    name="$1"
    "$CLI" "$OUT/$name.spv" >/dev/null 2>&1
    code=$?
    if [ "$code" -eq 0 ]; then
        echo "SMOKE FAIL: $name expected rejection (non-zero), got 0"
        failures=$((failures + 1))
    else
        echo "SMOKE ok: $name rejected (exit $code)"
    fi
}

expect_admit valid_canonical
expect_admit valid_minimal
expect_admit valid_access_chain

for fixture in bad_magic bad_version bound_too_large wordcount_zero truncated \
               cycle_self cycle_struct_pointer merge_not_label merge_placement \
               loop_bad_continue illegal_backedge unreachable_block access_oob \
               unaligned; do
    expect_reject "$fixture"
done

if [ "$failures" -ne 0 ]; then
    echo "cli_smoke: $failures failure(s)"
    exit 1
fi
echo "cli_smoke: all fixture expectations met"
exit 0

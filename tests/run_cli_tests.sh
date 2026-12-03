#!/bin/sh
# Fixture-driven CLI tests. Usage: run_cli_tests.sh <rme_gpt_check> <fixtures_dir>
set -u

BIN="$1"
FIX="$2"
failures=0

assert_exit() {
    file="$1"
    expected="$2"
    shift 2
    out=$("$BIN" "$FIX/$file" "$@" 2>&1)
    code=$?
    if [ "$code" -ne "$expected" ]; then
        echo "FAIL: $file expected exit $expected got $code"
        echo "$out"
        failures=$((failures + 1))
    else
        echo "ok: $file exit=$code"
    fi
}

assert_output_contains() {
    file="$1"
    needle="$2"
    out=$("$BIN" "$FIX/$file" 2>&1)
    if printf '%s\n' "$out" | grep -Fq "$needle"; then
        echo "ok: $file contains '$needle'"
    else
        echo "FAIL: $file missing '$needle'"
        echo "$out"
        failures=$((failures + 1))
    fi
}

assert_exit valid.conf 0
assert_exit alias_domain.conf 1
assert_exit cross_level.conf 1
assert_exit misaligned.conf 1
assert_exit table_not_root.conf 1

assert_output_contains alias_domain.conf "domain-overlap"
assert_output_contains cross_level.conf "cross-level-alias"
assert_output_contains misaligned.conf "alignment-error"
assert_output_contains table_not_root.conf "table-memory-violation"
assert_output_contains valid.conf "PASS"

# stdin support and brief format.
if "$BIN" -b - < "$FIX/alias_domain.conf" 2>&1 | grep -q "domain-overlap"; then
    echo "ok: stdin + brief output"
else
    echo "FAIL: stdin/brief path"
    failures=$((failures + 1))
fi

# Parse error via stdin -> exit 2.
printf 'not-a-directive\n' | "$BIN" - >/dev/null 2>&1
code=$?
if [ "$code" -eq 2 ]; then
    echo "ok: parse error exit=2"
else
    echo "FAIL: parse error expected exit 2 got $code"
    failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
    echo "CLI tests: $failures failure(s)"
    exit 1
fi
echo "CLI tests: all passed"

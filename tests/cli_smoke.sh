#!/bin/sh
# Black-box smoke test for the bytepipe CLI. Usage: cli_smoke.sh <bytepipe_cli_path>
set -eu

CLI="$1"
WORK="${TMPDIR:-/tmp}"
IN="$WORK/bytepipe_cli_in.$$"
OUT="$WORK/bytepipe_cli_out.$$"
EXP="$WORK/bytepipe_cli_exp.$$"
trap 'rm -f "$IN" "$OUT" "$EXP"' EXIT

fail() {
  echo "cli_smoke: FAIL: $*" >&2
  if [ -f "$OUT" ] && [ -f "$EXP" ]; then
    echo "--- expected ---" >&2
    od -An -tx1 "$EXP" >&2 || true
    echo "--- actual ---" >&2
    od -An -tx1 "$OUT" >&2 || true
  fi
  exit 1
}

# Case 1: CRLF stripping, consecutive empty record, valid UTF-8 (e-acute).
printf 'a\r\nb\r\n\n\303\251\n' > "$IN"
printf 'a\nb\n\n\303\251\n' > "$EXP"
"$CLI" < "$IN" > "$OUT" || fail "case1 exit"
cmp -s "$OUT" "$EXP" || fail "case1 output mismatch"

# Case 2: same stream forced through 1-byte reads must match.
"$CLI" --chunk 1 < "$IN" > "$OUT" || fail "case2 exit"
cmp -s "$OUT" "$EXP" || fail "case2 chunk1 mismatch"

# Case 3: --no-utf8 passes invalid bytes through unchanged (plus LF terminator).
printf '\377\200\n' > "$IN"
"$CLI" --no-utf8 < "$IN" > "$OUT" || fail "case3 exit"
cmp -s "$OUT" "$IN" || fail "case3 passthrough mismatch"

# Case 4: custom delimiter '|' with consecutive empty record and no tail LF.
printf 'a|b||c' > "$IN"
printf 'a\nb\n\nc\n' > "$EXP"
"$CLI" --delim '|' < "$IN" > "$OUT" || fail "case4 exit"
cmp -s "$OUT" "$EXP" || fail "case4 delimiter mismatch"

# Case 5: trailing delimiter default CLI semantics suppress final empty tail;
# --keep-final-empty emits the extra empty record.
printf 'a\n' > "$IN"
printf 'a\n' > "$EXP"
"$CLI" < "$IN" > "$OUT" || fail "case5 exit"
cmp -s "$OUT" "$EXP" || fail "case5 default tail mismatch"
printf 'a\n\n' > "$EXP"
"$CLI" --keep-final-empty < "$IN" > "$OUT" || fail "case5 keep exit"
cmp -s "$OUT" "$EXP" || fail "case5 keep-final-empty mismatch"

echo "cli_smoke: OK"

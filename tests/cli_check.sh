#!/bin/bash
# End-to-end CLI checks over the checked-in corpus.
# Manifest format (tests/corpus/expect.tsv), one row per line:
#   <file>|<EXPECTED_CODE|CLEAN>|<extra CLI args>
set -u

SCAN="$1"
CORPUS="$2"
MANIFEST="$CORPUS/expect.tsv"

if [ ! -x "$SCAN" ]; then
  echo "cli_check: scanner not executable: $SCAN" >&2
  exit 2
fi
if [ ! -f "$MANIFEST" ]; then
  echo "cli_check: missing manifest $MANIFEST" >&2
  exit 2
fi

total=0
failed=0

while IFS='|' read -r file expect extra; do
  [ -z "${file:-}" ] && continue
  case "$file" in \#*) continue ;; esac
  total=$((total + 1))
  out=$("$SCAN" --json $extra "$CORPUS/$file" 2>&1)
  rc=$?

  if [ "$expect" = "CLEAN" ]; then
    if [ "$rc" -ne 0 ] || ! printf '%s' "$out" | grep -q '"findings":\[\]'; then
      echo "FAIL $file: expected clean (rc=$rc)"
      printf '%s\n' "$out" | head -8
      failed=$((failed + 1))
    else
      echo "ok   $file (clean)"
    fi
  else
    if printf '%s' "$out" | grep -q "\"code\":\"$expect\""; then
      echo "ok   $file -> $expect"
    else
      echo "FAIL $file: expected alert $expect (rc=$rc)"
      printf '%s\n' "$out" | head -8
      failed=$((failed + 1))
    fi
  fi
done < "$MANIFEST"

echo "cli_corpus: $total fixtures, $failed failures"
exit "$failed"

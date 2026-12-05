#!/bin/sh
# End-to-end check: generate fixtures with heif_guard_make_fixtures and run
# the heif-guard CLI over every valid/malicious sample.
#
# Args: <cli-binary> <fixture-generator-binary> <output-dir>

set -u

CLI="$1"
GENERATOR="$2"
OUTPUT_DIR="$3"

if [ -z "$CLI" ] || [ -z "$GENERATOR" ] || [ -z "$OUTPUT_DIR" ]; then
  echo "usage: $0 <cli> <generator> <output-dir>" >&2
  exit 2
fi

if ! "$GENERATOR" "$OUTPUT_DIR"; then
  echo "FAIL: fixture generator failed" >&2
  exit 1
fi

failures=0

for sample in "$OUTPUT_DIR"/valid_single.heif \
               "$OUTPUT_DIR"/valid_grid_2x2.heif \
               "$OUTPUT_DIR"/valid_single_idat.heif \
               "$OUTPUT_DIR"/unknown_brand.heif; do
  if [ ! -f "$sample" ]; then
    echo "FAIL: missing fixture $sample"
    failures=$((failures + 1))
  elif "$CLI" "$sample" >/dev/null 2>&1; then
    echo "PASS: admitted $(basename "$sample")"
  else
    echo "FAIL: expected admission for $(basename "$sample")"
    "$CLI" "$sample" || true
    failures=$((failures + 1))
  fi
done

malicious_count=0
for sample in "$OUTPUT_DIR"/mal_*.heif; do
  [ -e "$sample" ] || continue
  malicious_count=$((malicious_count + 1))
  if "$CLI" "$sample" >/dev/null 2>&1; then
    echo "FAIL: expected rejection for $(basename "$sample")"
    failures=$((failures + 1))
  else
    echo "PASS: rejected $(basename "$sample")"
  fi
done

if "$CLI" --json "$OUTPUT_DIR/mal_grid_count_mismatch.heif" 2>/dev/null \
     | grep -q "HEIF_GRID_TILE_COUNT_MISMATCH"; then
  echo "PASS: JSON diagnostic token present"
else
  echo "FAIL: JSON output missing HEIF_GRID_TILE_COUNT_MISMATCH"
  failures=$((failures + 1))
fi

if "$CLI" --json "$OUTPUT_DIR/valid_grid_2x2.heif" 2>/dev/null \
     | grep -q '"admissible": true'; then
  echo "PASS: JSON admissible flag for valid grid"
else
  echo "FAIL: JSON admissible flag missing for valid grid"
  failures=$((failures + 1))
fi

echo "cli_fixture_check: $malicious_count malicious fixtures, $failures failure(s)"
exit "$failures"

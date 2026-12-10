#!/usr/bin/env bash
# Cross-check tarstream fixtures against the system tar implementation
# (bsdtar/libarchive on macOS, GNU tar on Linux). Requires a built tree:
#   cmake -S . -B build && cmake --build build -j
# Usage: tools/oracle_crosscheck.sh [build-dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WS="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD="${1:-$WS/build}"
DUMP="$BUILD/tar_dump"
GEN="$BUILD/tar_gen_fixtures"

if [[ ! -x "$DUMP" || ! -x "$GEN" ]]; then
  echo "error: missing $DUMP or $GEN; build first (cmake -S . -B build && cmake --build build)" >&2
  exit 2
fi

TAR_BIN="${TAR:-$(command -v bsdtar || true)}"
[[ -z "$TAR_BIN" ]] && TAR_BIN="$(command -v tar)"
echo "using oracle tar: $TAR_BIN ($("$TAR_BIN" --version 2>&1 | head -1 || true))"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/tarstream-oracle.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
FIX="$WORK/fixtures"
mkdir -p "$FIX"
"$GEN" "$FIX" >/dev/null

fail=0
check_ok() { # name expected_exit
  local name="$1" expected="$2"
  if "$DUMP" "$FIX/$name" --check >"$WORK/$name.out" 2>"$WORK/$name.err"; then
    actual=0
  else
    actual=$?
  fi
  if [[ "$actual" -eq "$expected" ]]; then
    echo "PASS exit=$actual $name"
  else
    echo "FAIL $name: expected exit $expected, got $actual ($(cat "$WORK/$name.err"))" >&2
    fail=1
  fi
}

for f in pax_basic.tar ustar_basic.tar sparse_map.tar sparse_realsize.tar traversal_symlink.tar; do
  check_ok "$f" 0
done
for f in bad_checksum.tar pax_syntax.tar sparse_overlap.tar single_zero_block.tar sparse_negative.tar; do
  check_ok "$f" 1
done

# Sparse reconstruction must match the oracle's map-driven output. When an
# explicit GNU.sparse.realsize is present, tar_dump materializes the full logical
# size (trailing holes zero-filled); the oracle's stdout path stops at map end,
# so compare the map-covered prefix and the declared logical length separately.
# spec: archive:member:logical_size (0 => map end)
for spec in "sparse_map.tar:sparse.dat:1044" "sparse_realsize.tar:sparse2.dat:2048"; do
  arc="${spec%%:*}"; rest="${spec#*:}"; member="${rest%%:*}"; logical="${rest##*:}"
  mkdir -p "$WORK/mine-$arc"
  "$DUMP" "$FIX/$arc" --extract "$WORK/mine-$arc" >/dev/null
  "$TAR_BIN" -xOf "$FIX/$arc" "$member" > "$WORK/ref-$arc.bin"
  ref_len="$(wc -c <"$WORK/ref-$arc.bin" | tr -d ' ')"
  mine_len="$(wc -c <"$WORK/mine-$arc/$member" | tr -d ' ')"
  head -c "$ref_len" "$WORK/mine-$arc/$member" > "$WORK/mine-$arc.prefix"
  if ! cmp -s "$WORK/mine-$arc.prefix" "$WORK/ref-$arc.bin"; then
    echo "FAIL sparse prefix mismatch for $arc/$member" >&2; fail=1; continue
  fi
  if [[ "$logical" != "0" && "$mine_len" != "$logical" ]]; then
    echo "FAIL $arc/$member logical size: tar_dump=$mine_len expected=$logical" >&2; fail=1; continue
  fi
  if [[ "$logical" == "0" && "$mine_len" != "$ref_len" ]]; then
    echo "FAIL $arc/$member length: tar_dump=$mine_len oracle=$ref_len" >&2; fail=1; continue
  fi
  echo "PASS sparse $arc/$member map-prefix=$ref_len tar_dump_size=$mine_len logical=$logical"
done

# Plain ustar tree extraction must be identical.
mkdir -p "$WORK/mine-ustar" "$WORK/ref-ustar"
"$DUMP" "$FIX/ustar_basic.tar" --extract "$WORK/mine-ustar" >/dev/null
"$TAR_BIN" -xf "$FIX/ustar_basic.tar" -C "$WORK/ref-ustar"
if diff -r "$WORK/mine-ustar" "$WORK/ref-ustar" >/dev/null; then
  echo "PASS ustar extraction tree matches $TAR_BIN"
else
  echo "FAIL ustar extraction tree differs" >&2
  diff -r "$WORK/mine-ustar" "$WORK/ref-ustar" | head -20 >&2 || true
  fail=1
fi

# Traversal symlink must be refused by the safe default extractor.
mkdir -p "$WORK/trav"
if "$DUMP" "$FIX/traversal_symlink.tar" --extract "$WORK/trav" >/dev/null 2>"$WORK/trav.err"; then
  echo "FAIL traversal symlink was accepted" >&2; fail=1
else
  echo "PASS traversal symlink refused: $(cat "$WORK/trav.err")"
fi

if [[ "$fail" -ne 0 ]]; then echo "ORACLE CROSSCHECK FAILED" >&2; exit 1; fi
echo "ORACLE CROSSCHECK OK"

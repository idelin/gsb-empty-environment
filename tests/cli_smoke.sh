#!/bin/sh
# End-to-end smoke test: emit fixtures with the unit-test binary, then drive
# the jbd2_verify CLI over accepting and rejecting images.
set -eu

TEST_BIN="$1"
CLI_BIN="$2"
FIXTURE_DIR="$3"

mkdir -p "$FIXTURE_DIR"
"$TEST_BIN" --emit-fixtures "$FIXTURE_DIR"

# Compliant multi-transaction image with revoke + escape: must be accepted.
"$CLI_BIN" "$FIXTURE_DIR/valid_multi.img" \
    --fs-blocks 1000000 \
    --protect 8192:8194 \
    --journal 50000:50128 >/dev/null

# CRC tampering must be rejected with the superblock checksum code (11).
if "$CLI_BIN" "$FIXTURE_DIR/tampered_sb.img" \
        --fs-blocks 1000000 \
        --journal 50000:50128 --json 2>/dev/null | grep -q '"error_code": 11'; then
    :
else
    echo "smoke: tampered_sb.img was not rejected as SuperblockChecksum (code 11)" >&2
    exit 1
fi

# Target beyond filesystem boundary must be rejected.
if "$CLI_BIN" "$FIXTURE_DIR/out_of_fs.img" --fs-blocks 1000 >/dev/null 2>&1; then
    echo "smoke: out_of_fs.img was accepted" >&2
    exit 1
fi

# Target inside the journal physical extent must be rejected.
if "$CLI_BIN" "$FIXTURE_DIR/self_journal.img" \
        --fs-blocks 1000000 --journal 7000:7128 >/dev/null 2>&1; then
    echo "smoke: self_journal.img was accepted" >&2
    exit 1
fi

# Malformed revoke r_count must be rejected.
if "$CLI_BIN" "$FIXTURE_DIR/bad_revoke.img" --fs-blocks 1000000 >/dev/null 2>&1; then
    echo "smoke: bad_revoke.img was accepted" >&2
    exit 1
fi

# Escape-only compliant image must be accepted.
"$CLI_BIN" "$FIXTURE_DIR/escape_only.img" --fs-blocks 1000000 >/dev/null

# JSON output must parse as a non-empty document and report acceptance.
"$CLI_BIN" "$FIXTURE_DIR/escape_only.img" --fs-blocks 1000000 --json \
    | grep -q '"accepted": true'

echo "cli_smoke: all checks passed"

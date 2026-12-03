#!/usr/bin/env bash
# Regenerate the cross-language golden vector fixtures used by the test suite.
#
# Oracles (independent implementations of the canonical spec):
#   - murmur_ref.c   : canonical MurmurHash3_x86_32 C reference (anchor prints)
#   - gen_vectors.go : independent Go translation + fractional slice oracle,
#                      emits test/vectors/reference-vectors.json
#   - render_ts_vectors.py : renders the JSON into the typed TS fixture
#
# Requires: gcc, go (stdlib only), python3.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"
VECTOR_DIR="${WORKSPACE_DIR}/test/vectors"
mkdir -p "${VECTOR_DIR}"

echo "[1/3] building C MurmurHash3 reference and printing anchor vectors"
cc -O2 -Wall -o "${TMPDIR:-/tmp}/murmur_ref" "${SCRIPT_DIR}/murmur_ref.c"
"${TMPDIR:-/tmp}/murmur_ref" | head -8

echo "[2/3] running independent Go oracle"
GO_STAGE="$(mktemp -d "${TMPDIR:-/tmp}/gsb-murmur-vectors.XXXXXX")"
trap 'rm -rf "${GO_STAGE}"' EXIT
cp "${SCRIPT_DIR}/gen_vectors.go" "${GO_STAGE}/gen_vectors.go"
cat > "${GO_STAGE}/go.mod" <<'EOF'
module murmurvectors

go 1.22
EOF
(cd "${GO_STAGE}" && go run gen_vectors.go "${VECTOR_DIR}/reference-vectors.json")

echo "[3/3] rendering typed TypeScript fixture"
python3 "${SCRIPT_DIR}/render_ts_vectors.py" \
  "${VECTOR_DIR}/reference-vectors.json" \
  "${VECTOR_DIR}/reference-vectors.ts"

echo "OK: vectors regenerated under ${VECTOR_DIR}"

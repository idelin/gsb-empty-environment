#!/bin/sh
set -eu

decode=$1
fixture=$2

tsv_output=$("$decode" --format tsv "$fixture")
tsv_expected=$(printf '1\tN\t1.00\n2\tC\t.\n3\tO\t?')
if [ "$tsv_output" != "$tsv_expected" ]; then
  printf 'TSV smoke mismatch\nExpected:\n%s\nActual:\n%s\n' \
    "$tsv_expected" "$tsv_output" >&2
  exit 1
fi

json_output=$("$decode" --format jsonl "$fixture")
case "$json_output" in
  *'"row":3'*'"cells":["3","O","?"]'*'"semantics":["text","text","unknown"]'*)
    ;;
  *)
    printf 'JSON smoke mismatch: %s\n' "$json_output" >&2
    exit 1
    ;;
esac

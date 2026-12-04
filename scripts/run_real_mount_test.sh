#!/usr/bin/env bash
# Run the real-mount boundary test inside a private user+mount namespace so the
# test process can create tmpfs and bind mounts without root privileges.
# Exit 77 means "environment unsupported" and is reported as CTest SKIP.
set -u

BIN="${1:-}"
if [[ -z "$BIN" || ! -x "$BIN" ]]; then
  echo "usage: $0 <ss_real_mount_test binary>" >&2
  exit 77
fi

if ! command -v unshare >/dev/null 2>&1; then
  echo "SKIP: unshare(1) not available"
  exit 77
fi

if ! unshare -m -r true 2>/dev/null; then
  echo "SKIP: cannot create private user/mount namespace (unshare -m -r)"
  exit 77
fi

exec unshare -m -r "$BIN"

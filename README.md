# ReiserFS v3.6 static audit library

Pure C++17 library for offline validation of untrusted ReiserFS v3.6
images. It does not mount the filesystem and never trusts on-disk counts,
offsets, levels, or block numbers.

## Coverage

- Parses the little-endian superblock at byte offset `64 KiB`.
- Accepts `ReIsEr2Fs` and `ReIsEr3Fs`, validates block size, block count,
  root block, tree height, bitmap count, and journal bounds.
- Walks the S+Tree from `s_root_block`, requiring exact level descent to
  level 1 and rejecting cycles or repeated nodes.
- Validates the 24-byte block head, internal v2 key ordering, child
  counts, free-space accounting, and parent/child separator bounds.
- Validates every leaf item range, non-overlap, free-space accounting,
  and packed body layout.
- Decodes indirect items and checks referenced metadata blocks, journal
  blocks, free bitmap bits, and duplicate physical block ownership.
- Uses on-demand bitmap loading so huge block counts do not force
  proportional host memory allocation.

## API

```cpp
#include "reiserfs_audit.h"

auto report = reiserfs::audit_image_file("disk.img");
if (!report.ok()) {
    for (const auto &diagnostic : report.diagnostics) {
        // diagnostic.code, diagnostic.block, diagnostic.offset, message
    }
}
```

`audit_image_bytes()` is provided for in-memory fixtures, and custom
sources can implement `reiserfs::ImageReader`. `AuditOptions` controls the
node/diagnostic limits and optional allocation/packing checks.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The test suite builds synthetic images for a valid three-level S+Tree,
inverted internal keys, a child-pointer cycle, overlapping leaf bodies,
cross-object block reuse, reserved/free-block indirect references, bad
superblock fields, journal violations, and malformed node levels.

# HAMMER2 Image Static Audit Library

`hammer2_audit` is a C++17, standard-library-only static library for offline
security review of untrusted DragonFly BSD HAMMER2-style disk images. It parses
the three-layer little-endian layout used by this audit model and rejects
malformed volume headers, physical-range aliases, radix-tree cycles/DAG sharing,
key-range violations, and Freemap free-space aliasing.

The project also builds a small CLI and a self-contained unit-test executable.

## Build and Test

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The library is `build/libhammer2_audit.a`; the CLI is
`build/hammer2_audit_cli`. The CLI returns `0` for a clean image, `1` when one
or more audit findings are present, and `2` for usage errors.

With Apple Command Line Tools where `/usr/bin/ar` is an inactive `xcode-select`
shim, CMake automatically prefers
`/Library/Developer/CommandLineTools/usr/bin/ar` and `ranlib` when present.

## Embedding

```cpp
#include "hammer2_audit/hammer2_audit.hpp"

int main(int argc, char** argv) {
    h2audit::AuditResult result = h2audit::auditFile(argv[1]);
    std::cout << result.report();
    return result.clean ? 0 : 1;
}
```

For an in-memory image, use `h2audit::auditBytes(data, size)` or
`h2audit::auditVector(image)`. `AuditResult::hasCode(h2audit::Code::RadixCycle)`
and `AuditResult::find(...)` provide machine-readable verdicts.

## Implemented Layout Contract

All multi-byte integers are little-endian.

- Volume header slot size: `65536` bytes; up to four slots at
  `slot * 65536`.
- Volume magic: `0x1130201105060708` stored as a little-endian `uint64`.
- Header fields:
  - version `uint32` at offset `8`; supported version is `1`.
  - `mirror_tid` `uint64` at offset `16`.
  - `volu_size` `uint64` at offset `24`.
  - `sroot_blockset` at offset `64`: four `128`-byte `blockref` values.
  - `freemap_blockset` at offset `576`: four `128`-byte `blockref` values.
  - IEEE CRC32 `uint32` at offset `1088`, calculated over header bytes
    `[0, 1088)`.
- The active header is the CRC-valid, magic-matching candidate with the highest
  `mirror_tid`; ties select the higher slot.

Each `hammer2_blockref_t` is exactly `128` bytes:

| Offset | Size | Field |
|---:|---:|---|
| `0` | 1 | type: `EMPTY=0`, `INODE=1`, `INDIRECT=2`, `DATA=3`, `FREEMAP_NODE=4`, `FREEMAP_LEAF=5` |
| `1` | 1 | methods |
| `2` | 2 | flags |
| `8` | 8 | radix-tree key |
| `16` | 8 | key bit width |
| `24` | 8 | mirror transaction id |
| `32` | 8 | `data_off`; low 6 bits are `radix`, high bits cleared of low 6 form the physical offset |
| `40` | 4 | block content checksum |

The physical block size is `1ULL << radix`. Legal `radix` values are `[6, 16]`,
covering 64 bytes through 64 KiB. A key with width `keybits` covers the closed
interval `[key, key + 2^keybits - 1]`.

A `FREEMAP_LEAF` payload is a raw 2-bit bitmap. Each bitmap byte encodes four
16 KiB physical slots; state values are `00` unallocated, `01` reserved,
`10` pending reclaim, and `11` allocated. The leaf key is the absolute index of
its first 16 KiB slot, and its key interval matches `bitmap_bytes * 4` entries.

## Detection Coverage

- Volume magic/version/CRC validation, highest-`mirror_tid` replica selection,
  all-replica failure, and `volu_size`/image-length conflict.
- Invalid radix, bad physical alignment, 64-bit range overflow, out-of-volume
  and out-of-file offsets, and coverage of any 64 KiB volume-header slot.
- Sort-and-sweep physical interval indexing for partial and identical overlaps,
  including metadata/data and cross-type aliases.
- Non-recursive DFS with an active ancestor set and an expanded-block set:
  - ancestor physical-block cycles;
  - shared `INDIRECT`/`FREEMAP_NODE` blocks and exponential DAG expansion;
  - child `keybits >= parent.keybits`;
  - child key intervals outside the parent interval;
  - overlapping sibling key intervals.
- Freemap resolution for every reachable leaf and alias checks for all active
  `sroot` blocks: missing leaf coverage or a `00` unallocated 16 KiB slot raises
  `FREEMAP_LEAF_MISSING` or `FREEMAP_UNALLOCATED_ALIAS`.
- Bounded traversal and finding collection to prevent malformed-tree resource
  exhaustion.

## Tests

`tests/test_hammer2_audit.cpp` contains the self-contained tests.
`tests/image_builder.hpp` builds a valid four-replica image with an
`sroot` indirect/inode/data chain and a consistent Freemap, plus a compact
shared-node DAG bomb. The tests assert zero findings for the valid image and
presence of the exact vulnerability code for each attacked sample:

- invalid `radix` (`5` and `17`);
- out-of-volume/out-of-file and unaligned offsets;
- physical interval overlap;
- radix parent/child cycle;
- shared-node DAG bomb;
- key-bit regression, parent interval escape, and sibling overlap;
- Freemap unallocated alias and missing leaf coverage;
- four corrupted header CRCs, bad magic in every replica, and volume-size
  conflict.

The code compiles cleanly with Apple Clang using
`-std=c++17 -Wall -Wextra -Wpedantic -Werror`, and the tests also pass under
AddressSanitizer and UndefinedBehaviorSanitizer.

## Repository Layout

- `include/hammer2_audit/hammer2_audit.hpp`: public C++17 API and format codes.
- `src/hammer2_audit.cpp`: CRC32, parsing, traversal, indexing, and verdicts.
- `tools/hammer2_audit_main.cpp`: command-line scanner.
- `tests/image_builder.hpp`: deterministic test-image builder and mutation helpers.
- `tests/test_hammer2_audit.cpp`: unit and attack-regression tests.
- `CMakeLists.txt`: static library, CLI, and CTest configuration.

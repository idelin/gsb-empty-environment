# dm-verity Offline Integrity Verification Gateway

An embeddable, zero-dependency C++17 static library that performs offline,
end-to-end integrity recomputation and parameter security auditing of Linux
`dm-verity` partition images **before** a read-only root filesystem is
deployed. SHA-256 and SHA-512 are implemented from scratch (FIPS 180-4); no
third-party code is used.

## Threat model

The gateway rejects images that attempt to bypass integrity protection via:

- **Version downgrade** — only superblock `version == 1` (salted) is
  accepted. The deprecated `version == 0` format is refused outright.
- **Algorithm downgrade** — only `sha256` / `sha512` are allowed; `md5`,
  `sha1` and any unknown algorithm are refused.
- **Block-size abuse** — `data_block_size` / `hash_block_size` must be powers
  of two in `[512, 65536]`, and `hashes_per_block >= 2`.
- **Arithmetic overflow** — `data_blocks * data_block_size`, hash-level byte
  sizes and FEC spans are checked for 64-bit overflow before multiplication.
- **Data or tree tampering** — every block and every intermediate Merkle
  node is recomputed as `Hash(salt || block_bytes)` and compared byte-for-byte.
  The first mismatch is localized to level / tree block / slot / byte offset.
- **Padding poison** — unused digest slots and the tail of every hash block
  must be all zero; hidden bytes in padding gaps are detected.
- **Malformed FEC** — RS roots must be in `[2, 24]`, the FEC region must not
  overlap data/hash areas and must not overflow, and must provide enough
  parity to cover the protected region.

## Layout

```
include/dmverity/dm_verity.hpp   Public API (superblock, geometry, verify, FEC)
include/dmverity/sha.hpp         Streaming SHA-256 / SHA-512 classes
src/dm_verity.cpp                Parser, geometry, full/path verifier, FEC audit
src/sha.cpp                      FIPS 180-4 hash implementations
tests/                           Zero-dependency unit tests + image builder
CMakeLists.txt                   Static library + CTest targets
```

## Building

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The library and tests compile with
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror`
and produce no warnings. The output is a single static archive
`libdmverity.a` plus four test executables. Set `-DDMVERITY_BUILD_TESTS=OFF`
to build only the library.

## Public API

### Superblock parsing and baseline audit

```cpp
dmverity::ParseResult r = dmverity::parse_superblock(raw_bytes, raw_size);
if (r.error) { /* r.error.code / .message describe the rejection */ }
const dmverity::Superblock& sb = r.superblock;
const dmverity::TreeGeometry& geo = r.geometry;
```

The parser validates the `"verity\0\0"` magic, version, hash type, UUID,
algorithm, both block sizes, `data_blocks`, salt policy (1–256 bytes; zero
salt rejected by default) and trailing-residue padding. The canonical kernel
superblock is 600 bytes; a 512-byte sector layout is accepted when the salt
fits inside it.

### Full-tree verification

```cpp
dmverity::DmvError e = dmverity::verify_image(
    sb, geo, data_ptr, data_size, hash_ptr, hash_size, pinned_root_digest);
```

Geometry mirrors the kernel `verity_hash_at_level()` formula:

- `hashes_per_block = hash_block_size / digest_size` (must be `>= 2`)
- level 0 hashes all `data_blocks` data blocks and stores
  `ceil(data_blocks / hashes_per_block)` hash blocks
- each higher level hashes the blocks of the level below until one root block
  remains

Every block digest is `Hash(salt || block_bytes)`; partial hash blocks are
zero-padded and the padding is audited. The root digest is compared byte for
byte against the externally pinned signature root hash.

### Single-block logarithmic path

```cpp
dmverity::DmvError e = dmverity::verify_block_path(
    sb, geo, data_ptr, data_size, hash_ptr, hash_size, block_index, root);
```

Reads only the blocks on the Merkle path of one data block (O(tree height)
block accesses) and localizes any mismatch precisely.

### FEC audit

```cpp
dmverity::FecParameters fec{fec_blocks, fec_roots, fec_start};
dmverity::DmvError e = dmverity::audit_fec_parameters(
    fec, geo, data_block_size, hash_block_size, data_blocks);
```

`fec_blocks == 0` disables FEC. Otherwise roots are range-checked, the FEC
start must be past the data+hash region, and all multiplication/addition is
overflow-checked.

### Error localization

On failure `DmvError::location` reports:

| Field         | Meaning                                              |
| ------------- | ---------------------------------------------------- |
| `level`       | Tree level (0 hashes data blocks; root is the top)   |
| `tree_block`  | On-disk hash block index on that level               |
| `slot_index`  | Digest slot inside the block                         |
| `byte_offset` | Exact byte offset inside `hash_block_size`           |
| `child_block` | Child entity covered by the offending digest         |

## Test coverage

45 assertions across four suites:

- `dmverity_test_sha` — FIPS 180-4 known-answer vectors (empty, `"abc"`,
  one-million-byte message) and streaming chunk-boundary consistency for both
  hashes.
- `dmverity_test_superblock` — valid sha256/sha512 baselines, magic, version-0
  and unknown-version rejection, hash-type, sha1/md5 downgrade, block-size
  boundaries, zero/overflow `data_blocks`, salt policy and padding residue.
- `dmverity_test_tree` — single- and multi-level (up to four-level) geometry
  for both algorithms, full-tree verification, all-block path verification,
  data/hash size mismatch and strict hash-size enforcement.
- `dmverity_test_tamper` — single data-byte tamper localization, intermediate
  node tamper localization, non-zero padding poison, root-digest pinning,
  block-index bounds and the full FEC boundary/overflow matrix.

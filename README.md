# UBIFS Static Audit Library

A C++17, standard-library-only static detector for raw UBIFS LEB images. It is
designed for firmware analysis gateways that inspect a third-party UBIFS volume
before mounting. The library never mounts the image and never executes code from
it; it parses bounded on-flash structures and returns severity-ranked alerts.

## Input Model

The default input is a concatenated UBIFS volume image: LEB 0 contains the
superblock, LEB 1 and LEB 2 contain master nodes, and subsequent LEBs contain
index, inode, directory-entry and data nodes. UBI EC/VID headers are not part of
this raw UBIFS payload.

For a standalone LEB buffer or a geometry whose superblock cannot be trusted,
pass `Options::leb_size` and optionally `Options::leb_count`. When those values
are zero, geometry is derived from the validated superblock fields.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/ubifs_audit_cli path/to/ubifs-image.ubifs --json
./build/ubifs_audit_cli path/to/ubifs-image.ubifs
```

The CLI exits `0` when no alerts are present and `1` when the report contains
findings; file-read or usage errors return `2`.

## Library API

```cpp
#include <ubifs_audit/ubifs_audit.hpp>

void inspect(const std::uint8_t* data, std::size_t size) {
    ubifs_audit::Options options;  // defaults: CRC on, exhaustive magic scan
    const ubifs_audit::Report report = ubifs_audit::analyzeImage(data, size, options);

    for (const ubifs_audit::Alert& alert : report.alerts) {
        // alert.severity, alert.code, alert.code_name,
        // alert.location.leb, alert.location.offset, alert.message, alert.detail
    }

    std::string text = report.toText();
    std::string json = report.toJson();
}
```

`Report::alerts` is sorted from `Critical` to `Info`, then by stable code and
image location. `Report::nodes` and `Report::branches` expose the parsed
inventory for platform-side correlation.

## Detection Coverage

- Common header: UBIFS magic `0x06101831`, little-endian fields, node type and
  full `ch_len`; UBIFS CRC-32 uses seed `0xFFFFFFFF`, reflected polynomial
  `0xEDB88320`, no final XOR, over bytes `[8, ch_len)`.
- Superblock: parses key hash/format, I/O and LEB geometry, LEB count, format
  and compression fields; checks buffer/geometry consistency.
- Master node: recognizes type `7`, selects the newest CRC-valid master by
  commit number/sequence, checks the fixed LEB 1/2 area and validates
  `root_lnum/root_offs/root_len` at offsets `48/52/56`.
- Indexing node: parses type `9`, `child_cnt`, `level` and 20-byte branches
  (12-byte branch header plus 8-byte simple key); checks declared branch count,
  semantic key order using the two little-endian key words, target LEB/offset/
  length bounds and level/type consistency.
- B+ tree safety: follows the master root with bounded depth/node traversal and
  reports pointer rings that return to an ancestor.
- Node bounds: every candidate length is checked against the LEB and raw buffer;
  length values that overflow or cross an LEB boundary produce critical alerts.
- Interval overlap: CRC-valid node intervals in the same LEB are swept and
  overlapping intervals are reported.
- Metadata: validates Inode key, Data node block size and Dent fixed fields.
  Dent layout uses the stable key area at offset 24, target inode at 40,
  target type at 49, `nlen` at 50 and name at 56.
- Directory safety: checks `nlen` against node length, empty names, embedded NUL,
  `/` and `\` separators, reserved `.`/`..` names, embedded/index key consistency,
  and cycles in the parent-inode to child-directory graph.
- DoS protection: branch parsing is limited by the actual node length rather
  than trusting `child_cnt`; index traversal has depth/node caps; alert count is
  capped.

## Tests

`tests/test_ubifs_audit.cpp` contains a self-contained image builder and no
external test framework. It builds a valid two-level index layout with
superblock, duplicate master nodes, index nodes, inode/data nodes and directory
entries, then mutates or rebuilds images for:

- clean valid layout and complete branch/node inventory;
- empty, truncated and geometry-mismatched buffers;
- superblock magic, CRC and truncated fields;
- missing master, stale/newest master selection, out-of-range and wrong-type
  index roots;
- descending/duplicate index keys, truncated branch arrays, out-of-range branch
  pointers and ancestor cycles;
- node lengths crossing LEB boundaries, extreme length overflow and overlapping
  valid nodes;
- illegal slash/backslash/NUL/reserved directory names, oversized `nlen`,
  two-directory and self parent cycles;
- text/JSON serialization and CLI behavior.

The tests pass under normal builds and under AddressSanitizer plus
UndefinedBehaviorSanitizer in the development environment.

## Scope Notes

This is a structural/static security audit, not a full UBIFS replay or extraction
engine. It does not decompress data nodes, verify UBIFS authentication HMACs,
replay the journal/LPT, or parse UBI EC/VID wrappers. Those layers can be added
by a platform using the reported node/branch inventory.

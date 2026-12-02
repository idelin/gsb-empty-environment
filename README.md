# UDF Security Inspector

A dependency-free C++17 library for structural validation and attack detection of
ECMA-167 / ISO 13346 Universal Disk Format images (`.udf` and `.iso`).

The library is designed for terminal security engines and virtual optical-drive
gateways. It parses only bounded, validated structures and reports malformed or
hostile metadata instead of trusting attacker-controlled offsets.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The test executable synthesizes a complete minimal UDF image in memory and then
constructs adversarial variants. No external test framework or third-party
dependency is required.

Command-line inspection:

```sh
./build/udf_inspect path/to/image.udf
```

The CLI prints a textual report and exits with status `0` when no High/Critical
finding is present, `1` when an attack or structural violation is found, and
`2` for usage/read failures.

## Embedding API

```cpp
#include "udf_inspector/udf_inspector.hpp"

UdfPolicy policy;
policy.maxAdChainDepth = 32;
policy.maxDirectoryDepth = 64;

UdfInspector inspector(policy);
UdfReport report = inspector.inspectFile("sample.udf");

if (!report.accepted()) {
    for (const UdfFinding& finding : report.findings) {
        // finding.severity, finding.code, finding.codeName,
        // finding.message, finding.block, finding.offset
    }
}

// In-memory images are also supported:
UdfReport memoryReport = inspector.inspect(image.data(), image.size());
```

The exported public types are `UdfInspector`, `UdfReport`, `UdfFinding`, and
`UdfPolicy` (also available in `namespace udfinspect` with the `Udf` prefix).

## Implemented Checks

- **Descriptor Tag integrity**
  - ECMA-167 3/7.2 `TagChecksum`: unsigned byte sum of the 15 tag bytes
    excluding byte 4, modulo 256.
  - ITU-T CRC-16 with polynomial `0x1021` and initial value `0` over the
    `DescriptorCRCLength` payload bytes.
  - CRC range is checked against the containing logical sector.
  - `TagLocation` is compared with the current logical block.

- **Anchor, VDS, and partitions**
  - Searches anchor candidates at logical sectors `256`, `N-256`, and `N-1`
    across supported block sizes `512`, `1024`, `2048`, and `4096`.
  - Parses Anchor Volume Descriptor Pointer (Tag 2), Main/Reserve VDS extents,
    Primary Volume Descriptor (Tag 1), Partition Descriptor (Tag 5), and Logical
    Volume Descriptor (Tag 6).
  - Validates `LogicalBlockSize` as a power of two in `[512, 4096]`.
  - Parses Type 1 and Type 2 partition maps, including Virtual, Sparable, and
    Metadata identifier regions.
  - Detects partition ranges outside the image and pairwise physical-range
    overlap.
  - Parses Sparing Tables referenced by Sparable Partition Maps and checks
    remap targets, original addresses, and remap cycles.

- **File entries and allocation chains**
  - Parses File Entry (Tag 261) and Extended File Entry (Tag 266) ICB tags.
  - Checks strategy type 4/4096 context, file types for directories, regular
    files, and symbolic links, and ICB flag AD types: Short AD (8 bytes),
    Long AD (16 bytes), Extended AD (20 bytes), and inline ICB data.
  - Interprets the top two bits of each extent length as extent type.
  - Follows Extent Type 3 continuation ADs to Allocation Extent Descriptors
    (Tag 258), tracks visited AED blocks, and blocks self-loops, cycles, and
    excessive chain depth.
  - Validates AD lengths and resolved partition/block ranges.
  - Aggregates allocation lengths against `InformationLength` and detects
    physical byte/block ranges claimed by multiple file entries.

- **Directory entries and extended attributes**
  - Parses File Identifier Descriptors (Tag 257), including
    `LengthOfImplementationUse`, `LengthOfFileIdentifier`, and 4-byte alignment.
  - Decodes OSTA CS0 compressed Unicode (`0x08` 8-bit and `0x10` UTF-16BE).
  - Rejects NUL bytes, `/` separators, and `..` traversal names.
  - Builds the directory target graph and detects directory cycles and excessive
    nesting.
  - Parses inline and block-aligned External Attribute Header Descriptors
    (Tag 262).
  - Validates Implementation/Application attribute locations as monotonic and
    within `LengthOfExtendedAttributes`.
  - Walks Generic Attribute records and rejects zero-length records and records
    that overflow the EA area.

## Synthetic Coverage

`tests/udf_inspector_test.cpp` synthesizes a valid minimal UDF image containing:

- dual anchor copies and Main/Reserve VDS copies;
- two non-overlapping physical/Sparable partitions;
- a valid Sparing Table;
- a directory tree with FID records;
- regular, symbolic-link, Short/Long/Extended AD, and Extended File Entry cases;
- a valid inline Tag 262 EA sequence.

The same builder produces adversarial samples for:

- Tag Checksum corruption;
- Descriptor CRC corruption;
- `TagLocation` displacement with a recomputed tag checksum;
- overlapping partition ranges;
- Sparing remap cycles;
- Tag 258 self-referential AD chains and over-deep chains;
- CS0 8-bit and UTF-16BE `../evil` names;
- EA location offset overflow;
- zero-length EA records;
- cross-file physical block overlap.

## Safety Notes

All parser offsets and lengths are bounds-checked before reads. The library does
not mount filesystems, execute image content, allocate attacker-sized buffers
from descriptor lengths, or use dynamic loading.

# UDF Archive Metadata Mapper

A zero-third-party-dependency C++17 library for parsing ECMA-167 / UDF 2.50
volume metadata and translating UDF logical block addresses in archive images.
It is intended to be embedded in an archive image driver or forensic/restore
tool.

The implementation is built with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic
```

and the bundled tests pass under normal and AddressSanitizer/UBSan builds.

## Covered Format Areas

- ECMA-167 16-byte Descriptor Tag validation:
  - tag checksum is the modulo-256 sum of the other 15 tag bytes, excluding
    checksum byte 4;
  - descriptor body CRC-ITU-T with polynomial `0x1021`, initial value zero,
    no reflection and no final XOR.
- Anchor Volume Descriptor Pointer discovery at sector `256`, the last
    addressable sector `N`, and `N - 256`; invalid anchor copies are skipped.
- Volume Descriptor Sequence parsing for:
  - Primary Volume Descriptor;
  - Partition Descriptor, including start/length/number;
  - Logical Volume Descriptor and its partition-map table.
- Partition maps:
  - Type 1 physical partition maps;
  - Type 2 Virtual Partition Map for VAT;
  - Type 2 Sparable Partition Map, including packet length, table count and
    Sparing Table locations.
- Virtual Allocation Table pipeline:
  - scans backward from the end of the image for the latest valid File Entry
    whose ICB `FileType == 248`;
  - parses the UDF 2.0/2.5 VAT header, header length and `Uint32` virtual
    block array;
  - resolves `Virtual LBN -> backing partition LBN -> image Physical LBN`.
- Sparable partition pipeline:
  - loads each Sparing Table replica and skips replicas with tag/CRC or
    structural errors;
  - aligns requests to the configured packet granularity (for example 32
    sectors);
  - queries `original_location -> mapped_location` entries and preserves
    intra-packet offset;
  - handles passthrough, normal remapping, available slots
    (`0xFFFFFFFF`) and damaged spare slots (`0xFFFFFFF0`).
- Allocation Descriptors:
  - Short Allocation Descriptors (8 bytes);
  - Long Allocation Descriptors (16 bytes, including `lb_addr` and
    implementation use);
  - recorded/allocated extents;
  - allocated-but-not-recorded extents read as zeroes (sparse holes);
  - descriptor type bits in the top two length bits;
  - type-3 links to Allocation Extent Descriptors and bounded extent chains.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Inspect an image with the small CLI:

```sh
./build/udf_inspect /path/to/archive.udf
```

The test executable constructs synthetic ECMA/UDF images in memory. Its
fixtures exercise multiple appended VAT generations, primary AVDP corruption
and fallback to `N - 256`, a corrupted Sparing Table replica with transparent
remapping, damaged/free spare sentinels, CRC/checksum tamper rejection, and
short/long allocation chains with sparse zero reads.

## Library Usage

```cpp
#include "udf_archive/udf_archive.hpp"

using namespace udf_archive;

std::shared_ptr<IImage> image = std::make_shared<FileImage>("archive.udf");
// Or use MemoryImage for an in-memory archive buffer.

UdfReader reader(image);
const VolumeLayout& volume = reader.parseVolume();

const VatMapping vat = reader.findLatestVat();
const uint32_t physical_lbn = vat.resolve(virtual_lbn);

const PartitionMap* sparable_map =
    reader.findMap(PartitionMapKind::Type2Sparable);
const PartitionDescriptor* partition =
    reader.findPartition(sparable_map->partition_number);

const SparingTranslation translation =
    reader.translateSparable(*sparable_map, *partition, partition_lbn);

if (translation.resolution == SparingResolution::Remapped) {
  // translation.physical_lbn is the absolute image LBN.
} else if (translation.resolution == SparingResolution::Passthrough) {
  // translation.physical_lbn is partition_start + partition_lbn.
}
```

Low-level tag and CRC helpers are also public:

```cpp
TagCheckResult result = checkDescriptorTag(buffer.data(), buffer.size());
if (!result.checksum_valid || !result.crc_valid) {
  // Reject or try another replica.
}
uint16_t crc = crcItuT(body, body_length);
```

## Coordinate Conventions

- An image LBN is a sector index in the supplied `IImage`; the default sector
  size is 2048 bytes and can be changed through `ParseOptions`.
- Partition-relative allocation/VAT locations are resolved using the relevant
  `PartitionDescriptor.start_lbn`.
- Sparing entry mapped locations are absolute volume/image LBNs as defined by
  the UDF sparing layout; the requested block's offset inside its packet is
  added to the mapped packet base.
- `MemoryImage` and `FileImage` implement the simple random-read `IImage`
  interface, so an archive driver can also supply its own block-device or
  decompression-backed implementation.

## Layout

- `include/udf_archive/udf_archive.hpp` — public types and parser API.
- `src/udf_archive.cpp` — tag/CRC, volume parsing, VAT, sparing and extent
  chain implementation.
- `tests/test_udf.cpp` — zero-dependency assertion suite and synthetic image
  builder.
- `tools/udf_inspect.cpp` — command-line metadata inspector.
- `CMakeLists.txt` — static library, tests and inspector targets.

This library focuses on the requested metadata translation layer. It does not
yet implement a complete directory/FID/FSD file-tree walker or a writable UDF
generator.

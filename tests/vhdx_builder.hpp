#ifndef VHDX_AUDIT_TEST_VHDX_BUILDER_HPP
#define VHDX_AUDIT_TEST_VHDX_BUILDER_HPP

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "vhdx_audit/audit.hpp"
#include "vhdx_audit/crc32c.hpp"
#include "vhdx_audit/guid.hpp"

// Minimal, deterministic VHDX 1.0 image builder used by the unit tests. It
// emits the same on-disk layout the auditor understands (current MS-VHDX
// header layout, 32-byte metadata table header, interleaved BAT geometry) and
// exposes low-level patch/CRC helpers so each attack scenario can be crafted.
namespace vhdx_test {

constexpr std::uint64_t kMiB = 1ULL << 20;
constexpr std::uint64_t kHeader1Offset = 0x10000ULL;
constexpr std::uint64_t kHeader2Offset = 0x20000ULL;
constexpr std::uint64_t kRegionTable1Offset = 0x30000ULL;
constexpr std::uint64_t kRegionTable2Offset = 0x40000ULL;
constexpr std::uint64_t kMetadataRegionOffset = 0x100000ULL;
constexpr std::uint32_t kMetadataRegionLength = static_cast<std::uint32_t>(kMiB);
constexpr std::uint64_t kBatRegionOffset = 0x200000ULL;
constexpr std::uint32_t kBatRegionLength = static_cast<std::uint32_t>(kMiB);
constexpr std::uint64_t kPayloadDataOffset = 0x300000ULL;

struct BuilderConfig {
    std::uint32_t blockSize = static_cast<std::uint32_t>(kMiB);  // 1 MiB
    std::uint32_t logicalSectorSize = 512;
    std::uint32_t physicalSectorSize = 4096;
    std::uint64_t virtualDiskSize = 4ULL * kMiB;
    std::uint64_t fileSize = 8ULL * kMiB;
    bool hasParent = false;
    bool useLegacyFileParametersGuid = false;
    std::uint64_t headerSequence = 1;
    vhdx_audit::Guid logGuid{};  // zero GUID == no active log
    std::uint64_t logOffset = 0;
    std::uint32_t logLength = 0;
    std::string parentPath = "C:\\Forensics\\Base\\windows-base.vhdx";
    // (BAT logical block index, FileOffsetMB) pairs that are FULLY_PRESENT.
    std::vector<std::pair<std::size_t, std::uint64_t>> allocatedBlocks = {
        {0, 3},  // -> physical 0x300000
        {2, 4},  // -> physical 0x400000
    };
};

inline void putU8(std::vector<std::uint8_t>& image, std::uint64_t offset,
                  std::uint8_t value) {
    image[static_cast<std::size_t>(offset)] = value;
}

inline void putU16(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   std::uint16_t value) {
    std::size_t o = static_cast<std::size_t>(offset);
    image[o + 0] = static_cast<std::uint8_t>(value & 0xFFu);
    image[o + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

inline void putU32(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   std::uint32_t value) {
    std::size_t o = static_cast<std::size_t>(offset);
    for (int i = 0; i < 4; ++i) {
        image[o + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline void putU64(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   std::uint64_t value) {
    std::size_t o = static_cast<std::size_t>(offset);
    for (int i = 0; i < 8; ++i) {
        image[o + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline void putBytes(std::vector<std::uint8_t>& image, std::uint64_t offset,
                     const void* data, std::size_t length) {
    std::memcpy(image.data() + static_cast<std::size_t>(offset), data, length);
}

inline void writeGuid(std::vector<std::uint8_t>& image, std::uint64_t offset,
                      const vhdx_audit::Guid& guid) {
    putBytes(image, offset, guid.bytes.data(), guid.bytes.size());
}

inline void writeUtf16Le(std::vector<std::uint8_t>& image,
                         std::uint64_t offset, const std::string& text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        putU16(image, offset + i * 2,
               static_cast<std::uint16_t>(static_cast<unsigned char>(text[i])));
    }
}

// Recomputes the CRC-32C of a 4 KiB Header block with its Checksum field zeroed.
inline void recomputeHeaderCrc(std::vector<std::uint8_t>& image,
                               std::uint64_t headerOffset) {
    putU32(image, headerOffset + 0x04, 0);
    const std::uint32_t checksum =
        vhdx_audit::crc32c(image.data() + static_cast<std::size_t>(headerOffset), 4096);
    putU32(image, headerOffset + 0x04, checksum);
}

// Recomputes the CRC-32C of a 64 KiB Region Table block.
inline void recomputeRegionTableCrc(std::vector<std::uint8_t>& image,
                                    std::uint64_t tableOffset) {
    putU32(image, tableOffset + 0x04, 0);
    const std::uint32_t checksum =
        vhdx_audit::crc32c(image.data() + static_cast<std::size_t>(tableOffset),
                           64u * 1024u);
    putU32(image, tableOffset + 0x04, checksum);
}

struct HeaderFields {
    std::uint64_t sequenceNumber = 1;
    vhdx_audit::Guid fileWriteGuid =
        vhdx_audit::Guid::parse("11111111-1111-1111-1111-111111111111");
    vhdx_audit::Guid dataWriteGuid =
        vhdx_audit::Guid::parse("22222222-2222-2222-2222-222222222222");
    vhdx_audit::Guid logGuid{};
    std::uint16_t logVersion = 0;
    std::uint16_t version = 1;
    std::uint32_t logLength = 0;
    std::uint64_t logOffset = 0;
};

inline void writeHeader(std::vector<std::uint8_t>& image,
                        std::uint64_t offset, const HeaderFields& fields) {
    putBytes(image, offset + 0x00, "head", 4);
    putU64(image, offset + 0x08, fields.sequenceNumber);
    writeGuid(image, offset + 0x10, fields.fileWriteGuid);
    writeGuid(image, offset + 0x20, fields.dataWriteGuid);
    writeGuid(image, offset + 0x30, fields.logGuid);
    putU16(image, offset + 0x40, fields.logVersion);
    putU16(image, offset + 0x42, fields.version);
    putU32(image, offset + 0x44, fields.logLength);
    putU64(image, offset + 0x48, fields.logOffset);
    recomputeHeaderCrc(image, offset);
}

struct RegionEntrySpec {
    vhdx_audit::Guid guid;
    std::uint64_t fileOffset;
    std::uint32_t length;
    std::uint32_t required = 1;
};

inline void writeRegionTable(std::vector<std::uint8_t>& image,
                             std::uint64_t offset,
                             const std::vector<RegionEntrySpec>& entries) {
    putBytes(image, offset + 0x00, "regi", 4);
    putU32(image, offset + 0x04, 0);  // checksum placeholder
    putU32(image, offset + 0x08, static_cast<std::uint32_t>(entries.size()));
    putU32(image, offset + 0x0C, 0);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::uint64_t entry = offset + 0x10 + i * 32;
        writeGuid(image, entry + 0x00, entries[i].guid);
        putU64(image, entry + 0x10, entries[i].fileOffset);
        putU32(image, entry + 0x18, entries[i].length);
        putU32(image, entry + 0x1C, entries[i].required);
    }
    recomputeRegionTableCrc(image, offset);
}

inline std::uint32_t buildParentLocator(std::vector<std::uint8_t>& image,
                                        std::uint64_t itemOffset,
                                        const std::string& parentPath) {
    writeGuid(image, itemOffset + 0x00,
              vhdx_audit::guidVhdxParentLocatorType());
    putU16(image, itemOffset + 0x10, 0);  // reserved
    putU16(image, itemOffset + 0x12, 1);  // key/value count

    const std::string key = "parent_path";
    const std::uint32_t keyOffset = 20 + 12;  // after header + one KV record
    const std::uint16_t keyLengthBytes = static_cast<std::uint16_t>(key.size() * 2);
    const std::uint32_t valueOffset = keyOffset + keyLengthBytes;
    const std::uint16_t valueLengthBytes =
        static_cast<std::uint16_t>(parentPath.size() * 2);

    const std::uint64_t record = itemOffset + 20;
    putU32(image, record + 0x00, keyOffset);
    putU32(image, record + 0x04, valueOffset);
    putU16(image, record + 0x08, keyLengthBytes);
    putU16(image, record + 0x0A, valueLengthBytes);

    writeUtf16Le(image, itemOffset + keyOffset, key);
    writeUtf16Le(image, itemOffset + valueOffset, parentPath);
    return valueOffset + valueLengthBytes;
}

inline void buildMetadataRegion(std::vector<std::uint8_t>& image,
                                const BuilderConfig& config) {
    const std::uint64_t meta = kMetadataRegionOffset;
    putBytes(image, meta + 0x00, "metadata", 8);
    putU16(image, meta + 0x08, 0);  // reserved

    constexpr std::uint32_t kFpOffset = 0x10000;
    constexpr std::uint32_t kVdsOffset = 0x10008;
    constexpr std::uint32_t kLssOffset = 0x10010;
    constexpr std::uint32_t kPssOffset = 0x10014;
    constexpr std::uint32_t kVidOffset = 0x10020;
    constexpr std::uint32_t kParentOffset = 0x10100;

    putU32(image, meta + kFpOffset + 0, config.blockSize);
    putU32(image, meta + kFpOffset + 4, config.hasParent ? 0x2u : 0x0u);
    putU64(image, meta + kVdsOffset, config.virtualDiskSize);
    putU32(image, meta + kLssOffset, config.logicalSectorSize);
    putU32(image, meta + kPssOffset, config.physicalSectorSize);
    writeGuid(image, meta + kVidOffset,
              vhdx_audit::Guid::parse("33333333-3333-3333-3333-333333333333"));

    std::uint32_t parentLength = 0;
    if (config.hasParent) {
        parentLength = buildParentLocator(image, meta + kParentOffset,
                                          config.parentPath);
    }

    struct MetaEntrySpec {
        vhdx_audit::Guid id;
        std::uint32_t offset;
        std::uint32_t length;
        std::uint32_t flags;
    };
    std::vector<MetaEntrySpec> entries = {
        {config.useLegacyFileParametersGuid
             ? vhdx_audit::guidFileParametersLegacy()
             : vhdx_audit::guidFileParameters(),
         kFpOffset, 8, 0x4},
        {vhdx_audit::guidVirtualDiskSize(), kVdsOffset, 8, 0x6},
        {vhdx_audit::guidLogicalSectorSize(), kLssOffset, 4, 0x6},
        {vhdx_audit::guidPhysicalSectorSize(), kPssOffset, 4, 0x6},
        {vhdx_audit::guidVirtualDiskId(), kVidOffset, 16, 0x6},
    };
    if (config.hasParent) {
        entries.push_back({vhdx_audit::guidParentLocator(), kParentOffset,
                           parentLength, 0x4});
    }

    putU16(image, meta + 0x0A, static_cast<std::uint16_t>(entries.size()));
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::uint64_t entry = meta + 32 + i * 32;
        writeGuid(image, entry + 0x00, entries[i].id);
        putU32(image, entry + 0x10, entries[i].offset);
        putU32(image, entry + 0x14, entries[i].length);
        putU32(image, entry + 0x18, entries[i].flags);
        putU32(image, entry + 0x1C, 0);
    }
}

inline std::vector<std::uint8_t> buildCompliantImage(const BuilderConfig& config = {}) {
    std::vector<std::uint8_t> image(static_cast<std::size_t>(config.fileSize), 0);

    // File Type Identifier at 0x0.
    putBytes(image, 0x00, "vhdxfile", 8);
    writeUtf16Le(image, 0x08, "VHDX-AUDIT-BUILDER");

    // Two identical Header copies (equal sequence, identical content).
    HeaderFields header;
    header.sequenceNumber = config.headerSequence;
    header.logGuid = config.logGuid;
    header.logOffset = config.logOffset;
    header.logLength = config.logLength;
    writeHeader(image, kHeader1Offset, header);
    writeHeader(image, kHeader2Offset, header);

    // Two identical Region Table copies describing Metadata and BAT.
    const std::vector<RegionEntrySpec> regions = {
        {vhdx_audit::guidMetadataRegion(), kMetadataRegionOffset,
         kMetadataRegionLength, 1},
        {vhdx_audit::guidBatRegion(), kBatRegionOffset, kBatRegionLength, 1},
    };
    writeRegionTable(image, kRegionTable1Offset, regions);
    writeRegionTable(image, kRegionTable2Offset, regions);

    // Metadata region.
    buildMetadataRegion(image, config);

    // BAT payload entries plus recognizable payload patterns.
    for (const auto& [blockIndex, fileOffsetMB] : config.allocatedBlocks) {
        const std::uint64_t entryOffset =
            kBatRegionOffset + static_cast<std::uint64_t>(blockIndex) * 8;
        putU64(image, entryOffset, (fileOffsetMB << 20) | 6ULL);  // FULLY_PRESENT
        const std::uint64_t physicalOffset = fileOffsetMB << 20;
        const std::string marker =
            "VHDX-PAYLOAD-BLOCK-" + std::to_string(blockIndex);
        if (physicalOffset + marker.size() <= image.size()) {
            putBytes(image, physicalOffset, marker.data(), marker.size());
        }
    }

    return image;
}

inline bool writeImageFile(const std::vector<std::uint8_t>& image,
                           const std::string& path) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) return false;
    file.write(reinterpret_cast<const char*>(image.data()),
               static_cast<std::streamsize>(image.size()));
    return file.good();
}

}  // namespace vhdx_test

#endif  // VHDX_AUDIT_TEST_VHDX_BUILDER_HPP

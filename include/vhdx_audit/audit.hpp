#ifndef VHDX_AUDIT_AUDIT_HPP
#define VHDX_AUDIT_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "vhdx_audit/guid.hpp"

namespace vhdx_audit {

constexpr std::uint64_t kMiB = 1ULL << 20;

// Why an image was rejected / which structural attack was detected.
enum class Code : std::uint32_t {
    Ok = 0,

    FileReadError,
    FileTruncated,
    FileMagicBad,

    HeaderMagicBad,
    HeaderChecksumMismatch,
    HeaderVersionUnsupported,
    HeaderLogVersionInvalid,
    HeaderLogAlignmentInvalid,
    HeaderLogOverflow,
    HeaderLogOutOfBounds,
    HeaderLogInvadesHeaderArea,
    HeaderNoValidActive,
    HeaderSequenceFork,

    RegionTableMagicBad,
    RegionTableChecksumMismatch,
    RegionEntryCountTooLarge,
    RegionEntryBadGuid,
    RegionOffsetMisaligned,
    RegionLengthMisaligned,
    RegionOffsetOverflow,
    RegionOutOfBounds,
    RegionInvadesHeaderArea,
    RegionOverlapsLog,
    RegionOverlap,
    RegionDuplicateGuid,
    RegionTableNoValid,
    RegionMissingBat,
    RegionMissingMetadata,

    MetadataMagicBad,
    MetadataEntryCountTooLarge,
    MetadataItemOffsetInvalid,
    MetadataItemOutOfRegion,
    MetadataItemOverlap,
    MetadataRequiredItemMissing,

    FileParametersBlockSizeInvalid,
    FileParametersFlagsReservedSet,
    HasParentExternalDifferencing,
    ParentLocatorMissing,
    ParentHostPathLeak,

    DiskSizeNotSectorAligned,
    DiskSizeQuotaExceeded,
    LogicalSectorSizeInvalid,
    PhysicalSectorSizeInvalid,

    BatTruncatedForGeometry,
    BatInvalidState,
    BatReservedBitsSet,
    BatOffsetOutOfBounds,
    BatOverlapsProtectedStructure,
    BatBitmapPresentOnNonDifferencing,
    BatAliasDuplicateOffset,
    BatPhysicalOverlap,
};

enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

const char* codeName(Code code) noexcept;
const char* severityName(Severity severity) noexcept;

struct Finding {
    Code code = Code::Ok;
    Severity severity = Severity::Error;
    std::string message;
    std::string target;   // e.g. "header[1]@0x20000"
    std::uint64_t offset = 0;

    std::string describe() const;
};

struct AuditOptions {
    // Admission quota for Virtual Disk Size. Defaults to the VHDX specification
    // maximum of 64 TiB.
    std::uint64_t maxVirtualDiskBytes = 64ULL * (1ULL << 40);

    // When true (default), malformed/reserved bit patterns are reported.
    bool strict = true;
};

// Parsed view of one 4 KiB Header copy (offsets relative to the header block).
struct HeaderView {
    std::size_t copyIndex = 0;       // 0 -> 0x10000, 1 -> 0x20000
    std::uint64_t fileOffset = 0;
    bool present = false;
    bool magicOk = false;
    bool checksumOk = false;
    std::uint32_t storedChecksum = 0;
    std::uint32_t computedChecksum = 0;

    std::uint64_t sequenceNumber = 0;
    Guid fileWriteGuid{};
    Guid dataWriteGuid{};
    Guid logGuid{};
    std::uint16_t logVersion = 0;
    std::uint16_t version = 0;
    std::uint32_t logLength = 0;
    std::uint64_t logOffset = 0;

    bool crcValidForSelection() const noexcept { return magicOk && checksumOk; }
};

// One Region Table entry as decoded from the active Region Table.
struct RegionEntryView {
    std::size_t tableCopyIndex = 0;  // 0 -> 0x30000, 1 -> 0x40000
    std::size_t entryIndex = 0;
    Guid guid{};
    std::uint64_t fileOffset = 0;
    std::uint32_t length = 0;
    std::uint32_t required = 0;
};

struct RegionTableView {
    std::size_t copyIndex = 0;
    std::uint64_t fileOffset = 0;
    bool present = false;
    bool magicOk = false;
    bool checksumOk = false;
    std::uint32_t storedChecksum = 0;
    std::uint32_t computedChecksum = 0;
    std::uint32_t entryCount = 0;
};

struct MetadataItemView {
    Guid id{};
    std::uint32_t regionRelativeOffset = 0;
    std::uint32_t length = 0;
    std::uint32_t flags = 0;
};

struct MetadataInfo {
    bool tableMagicOk = false;
    std::uint16_t entryCount = 0;
    std::vector<MetadataItemView> items;

    bool hasFileParameters = false;
    std::uint32_t blockSize = 0;
    std::uint32_t fileParametersFlags = 0;
    bool leaveBlocksAllocated = false;
    bool hasParent = false;

    bool hasVirtualDiskSize = false;
    std::uint64_t virtualDiskSize = 0;

    bool hasLogicalSectorSize = false;
    std::uint32_t logicalSectorSize = 0;

    bool hasPhysicalSectorSize = false;
    std::uint32_t physicalSectorSize = 0;

    bool hasParentLocator = false;
    std::vector<std::string> parentPaths;
};

struct BatEntryView {
    std::size_t index = 0;
    bool isSectorBitmap = false;
    std::uint8_t state = 0;
    std::uint32_t reservedBits = 0;
    std::uint64_t fileOffsetMB = 0;
    std::uint64_t physicalOffset = 0;
    std::uint64_t extentLength = 0;
    bool mapped = false;  // state FULLY_PRESENT (6) or PARTIALLY_PRESENT (7)
};

struct BatInfo {
    std::uint64_t regionOffset = 0;
    std::uint64_t regionLength = 0;
    std::uint64_t chunkRatio = 0;
    std::uint64_t stride = 0;  // chunkRatio + 1
    std::size_t entryCount = 0;
    std::vector<BatEntryView> mappedEntries;
    std::size_t duplicateOffsetGroups = 0;
    std::size_t overlapPairs = 0;
};

struct AuditReport {
    std::vector<Finding> findings;
    AuditOptions options;

    std::size_t fileSize = 0;
    bool fileMagicOk = false;

    std::vector<HeaderView> headers;  // exactly two copies when readable
    int activeHeader = -1;            // index into headers

    std::vector<RegionTableView> regionTables;
    int activeRegionTable = -1;
    std::vector<RegionEntryView> regions;  // entries of the active table

    MetadataInfo metadata;
    BatInfo bat;

    // Admission decision: accepted only when no Error/Critical finding exists.
    bool accepted() const noexcept;
    bool hasCode(Code code) const noexcept;
    const Finding* find(Code code) const noexcept;
    std::string summary() const;
};

// Audits an in-memory VHDX image. The pointer form is the core entry point;
// the vector overload is a convenience for callers that own a byte buffer.
AuditReport auditBytes(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options = {});
AuditReport auditBytes(const std::vector<std::uint8_t>& image,
                       const AuditOptions& options = {});

// Reads the file at path into memory (pure C++17 stdlib I/O) and audits it.
// I/O failures are reported as Code::FileReadError instead of thrown.
AuditReport auditFile(const std::string& path, const AuditOptions& options = {});

}  // namespace vhdx_audit

#endif  // VHDX_AUDIT_AUDIT_HPP

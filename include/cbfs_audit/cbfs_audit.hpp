// SPDX-License-Identifier: MIT
//
// cbfs_audit: static security auditor for Coreboot File System (CBFS) images.
// Pure C++17 standard library, zero external dependencies.
//
// The library never parses untrusted input into host pointers: every on-flash
// integer is decoded big-endian and every offset/length arithmetic is checked.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cbfs_audit {

// Stable machine-readable finding identifiers. The string returned by
// findingCodeName() is suitable for log lines, SIEM rules and test assertions.
enum class FindingCode : std::uint32_t {
    IoError = 0,

    // Image / master header discovery and parsing.
    ImageTooSmall = 1,
    HeaderNotFound = 2,
    HeaderMagicMismatch = 3,
    HeaderVersionUnsupported = 4,
    HeaderTruncated = 5,
    HeaderOffsetOutOfBounds = 6,
    HeaderPointerSelfReference = 7,
    HeaderPointerOutOfBounds = 8,
    HeaderFieldInvalid = 9,
    HeaderAlignmentNonPowerOfTwo = 10,
    HeaderRomSizeMismatch = 11,

    // cbfs_file traversal and range arithmetic.
    FileHeaderTruncated = 20,
    FileMagicMismatch = 21,
    FileRangeWrap = 22,
    FileRangeOutOfBounds = 23,
    FileMetadataOffsetInvalid = 24,
    WalkZeroStep = 25,
    WalkBackward = 26,
    WalkLoopLimit = 27,

    // Filename handling.
    FilenameUnterminated = 30,
    FilenamePathTraversal = 31,

    // Nested cbfs_file_attribute chains.
    AttributeOffsetInvalid = 40,
    AttributeChainCycle = 41,
    AttributeLengthOutOfRange = 42,
    AttributeTruncated = 43,
    AttributeLengthInvalid = 44,
    AttributeAlignment = 45,

    // cbfs_stage payload metadata.
    StageHeaderTruncated = 50,
    StageLengthOutOfRange = 51,
    StageCompressionUnknown = 52,

    // Physical interval aliasing and decompression bombs.
    PayloadOverlap = 60,
    CompressionBomb = 70,
};

enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

const char* findingCodeName(FindingCode code) noexcept;
const char* severityName(Severity severity) noexcept;

struct Finding {
    FindingCode code = FindingCode::HeaderNotFound;
    Severity severity = Severity::Error;
    // Primary location of the problem as an absolute offset inside the image
    // (0 when no single offset is meaningful).
    std::uint64_t offset = 0;
    std::string message;
};

enum class HeaderFlavor : std::uint8_t {
    Unknown = 0,
    // Modern CBFS master header, magic "LARA" (0x4C415241), versions
    // 0x31100711 / 0x32100711, followed by "LARCHIVE" file headers.
    ModernLara = 1,
    // Legacy CBFS master header, magic "ORBC" (0x4F524243), version 0x31313131,
    // located through the top-aligned pointer stored at ROM end - 4.
    LegacyOrbc = 2,
};

enum class HeaderDiscoveryMethod : std::uint8_t {
    None = 0,
    Explicit = 1,
    TrailingPointer = 2,
    MagicScan = 3,
};

struct MasterHeaderInfo {
    bool present = false;
    HeaderFlavor flavor = HeaderFlavor::Unknown;
    HeaderDiscoveryMethod discovery = HeaderDiscoveryMethod::None;
    std::uint64_t image_offset = 0;       // Absolute offset of the master header.
    std::uint64_t region_base = 0;        // Start of the audited CBFS region.
    std::uint64_t region_size = 0;         // Size of the audited CBFS region.
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t rom_size = 0;
    std::uint32_t bootblock_size = 0;
    std::uint32_t align = 0;
    std::uint32_t first_file_offset = 0;  // Header `offset`: first file, region-relative.
    std::uint32_t trailing_pointer_value = 0;
    std::uint64_t trailing_pointer_slot = 0;
};

struct CompressionInfo {
    std::uint32_t algorithm = 0;           // 0 none, 1 LZMA, 2 LZ4 (legacy nrv2b), 3 ZSTD.
    std::uint32_t decompressed_size = 0;   // Declared output size in bytes.
};

struct AttributeRecord {
    std::uint64_t offset = 0;              // Absolute offset of the tag/len pair.
    std::uint32_t tag = 0;                 // Big-endian decoded tag.
    std::uint32_t length = 0;              // Declared total length including tag and len.
    bool recognized_compression = false;
    std::optional<CompressionInfo> compression;
};

struct StageInfo {
    std::uint64_t header_offset = 0;       // Absolute offset of the inline cbfs_stage.
    std::uint32_t compression = 0;
    std::uint64_t entry = 0;
    std::uint64_t load = 0;
    std::uint32_t length = 0;             // Stage payload length after cbfs_stage.
    std::uint32_t memlen = 0;             // Declared in-memory (decompressed) size.
    std::uint64_t payload_offset = 0;     // header_offset + sizeof(cbfs_stage).
};

struct FileRecord {
    std::string name;
    bool name_terminated = false;
    std::uint64_t header_offset = 0;       // Absolute offset of the cbfs_file header.
    std::uint32_t type = 0;
    std::uint32_t attributes_offset = 0;   // Relative to the file header (0 = none).
    std::uint32_t data_offset = 0;         // cbfs_file.offset: data start relative to header.
    std::uint32_t data_length = 0;         // cbfs_file.len: data length excluding metadata.
    std::uint64_t data_abs = 0;
    std::uint64_t data_end_abs = 0;
    bool found_by_chain = false;
    bool found_by_scan = false;
    std::vector<AttributeRecord> attributes;
    std::optional<StageInfo> stage;
};

struct AuditOptions {
    // CBFS region inside the supplied image. region_size == 0 means the region
    // runs from region_base to the end of the image.
    std::uint64_t region_base = 0;
    std::uint64_t region_size = 0;

    // Master header offset relative to region_base. -1 enables automatic
    // discovery (trailing pointer first, then magic scan).
    std::int64_t header_offset = -1;

    enum class Discovery { Auto, Explicit, TrailingPointer, MagicScan } discovery =
        Discovery::Auto;

    // Firmware decompression-bomb budget: a declared decompressed size may not
    // exceed max_expansion_ratio * physical payload size.
    std::uint64_t max_expansion_ratio = 100;
    // Absolute cap on any declared decompressed/stage memory size; 0 disables it.
    std::uint64_t max_decompressed_size = 0;

    // Defensive iteration caps for chain/attribute walks.
    std::uint32_t max_files = 4096;
    std::uint32_t max_attribute_records = 256;
};

struct AuditResult {
    // True when no Error/Critical finding was emitted. Warnings/Info do not
    // block admission unless the caller promotes them.
    bool accepted = false;
    std::size_t image_size = 0;
    MasterHeaderInfo header;
    std::vector<FileRecord> files;
    std::vector<Finding> findings;

    bool hasCode(FindingCode code) const;
    std::size_t countCode(FindingCode code) const;
    bool hasBlockers() const;
    // Multi-line human-readable report (English; stable code names).
    std::string report() const;
};

// Audit an in-memory image. The pointer is only accessed for size bytes and
// the call never throws for malformed content.
AuditResult auditBytes(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options = {});
AuditResult auditBuffer(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options = {});

// Load and audit an image file. An unreadable file produces an IoError finding.
AuditResult auditFile(const std::string& path, const AuditOptions& options = {});

} // namespace cbfs_audit

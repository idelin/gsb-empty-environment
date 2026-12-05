// udif_guard - static structural auditor for Apple UDIF (DMG) images.
//
// The library is a pure C++17 standard-library component intended to be linked
// directly into a terminal admission gateway or an image security scanner.
// It never mounts or decompresses the image: it parses the 512-byte big-endian
// koly trailer, extracts the blkx/mish block tables from the XML metadata and
// statically audits every logical sector interval and physical extent.

#ifndef UDIF_GUARD_UDIF_GUARD_HPP
#define UDIF_GUARD_UDIF_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace udif_guard {

// Wire constants of the UDIF structures audited by this component.
constexpr std::uint32_t kKolyMagic = 0x6B6F6C79u;  // 'k','o','l','y'
constexpr std::uint32_t kMishMagic = 0x6D697368u;  // 'm','i','s','h'
constexpr std::uint32_t kSectorSize = 512u;
constexpr std::uint32_t kKolyTrailerSize = 512u;
constexpr std::uint32_t kKolyVersion = 4u;
constexpr std::uint32_t kMishHeaderSize = 72u;
constexpr std::uint32_t kChunkEntrySize = 40u;
constexpr std::uint32_t kChunkEndMarker = 0xFFFFFFFFu;

// Mish chunk (block descriptor) type tags.
constexpr std::uint32_t kChunkZero = 0x00000000u;
constexpr std::uint32_t kChunkRaw = 0x00000001u;
constexpr std::uint32_t kChunkIgnore = 0x00000002u;
constexpr std::uint32_t kChunkComment = 0x7FFFFFFEu;
constexpr std::uint32_t kChunkZlib = 0x80000004u;
constexpr std::uint32_t kChunkBzip2 = 0x80000006u;
constexpr std::uint32_t kChunkLzfse = 0x80000008u;

// Human readable name for a chunk type tag (returns "unknown_0x........").
std::string chunk_type_name(std::uint32_t type_raw);

// True for the tags explicitly covered by the audit contract.
bool is_known_chunk_type(std::uint32_t type_raw);

// Entries that describe a logical sector range (including zero-fill runs).
bool chunk_carries_sectors(std::uint32_t type_raw);

// Entries that reference physical compressed/raw payload bytes in the DataFork.
bool chunk_has_physical_payload(std::uint32_t type_raw);

enum class Severity { Info, Warning, Error };

const char* severity_name(Severity severity);

// Stable machine-readable finding codes. Strings returned by
// finding_code_name() are stable snake_case identifiers suitable for logs,
// metrics and downstream policy engines.
enum class FindingCode {
    None = 0,
    ImageTooSmall,
    NullImageBuffer,
    KolyBadMagic,
    KolyBadVersion,
    KolyBadHeaderSize,
    RangeAddOverflow,
    RangeBeyondTrailer,
    ForksOverlap,
    XmlRangeEmpty,
    XmlDataNotFound,
    BlkxMishNotFound,
    Base64DecodeError,
    MishBadMagic,
    MishBadVersion,
    MishHeaderTruncated,
    MishEntryCountOverflow,
    MishTableTruncated,
    MishMissingEndMarker,
    MishEarlyEndMarker,
    MishTrailingBytes,
    UnknownChunkType,
    SectorRangeOverflow,
    SectorExceedsTable,
    SectorExceedsKolyLimit,
    SectorIntervalOverlap,
    PhysicalRangeOverflow,
    PhysicalOutsideDataFork,
    PhysicalAliasReuse,
    ZeroChunkWithPhysicalLength,
    DataChunkEmpty,
    BlockExpansionRatioExceeded,
    TotalExpansionRatioExceeded,
    TotalExpandedBytesCapExceeded,
    ExpandedBytesOverflow,
    FileReadError
};

const char* finding_code_name(FindingCode code);

struct Finding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Error;
    std::string message;
    std::uint64_t offset = 0;       // Relevant image / trailer / blob offset.
    std::uint64_t table_index = 0;  // Mish table ordinal (kInvalidIndex if N/A).
    std::uint64_t chunk_index = 0;  // Chunk entry ordinal (kInvalidIndex if N/A).
};

inline constexpr std::uint64_t kInvalidIndex = static_cast<std::uint64_t>(-1);

// Parsed big-endian koly trailer (exactly the last 512 bytes of the image).
struct KolyTrailer {
    bool present = false;
    std::uint32_t magic = 0;
    std::uint64_t trailer_offset = 0;  // Image offset of the trailer start.

    std::uint32_t version = 0;
    std::uint32_t header_size = 0;
    std::uint32_t flags = 0;
    std::uint64_t running_data_fork_offset = 0;
    std::uint64_t data_fork_offset = 0;
    std::uint64_t data_fork_length = 0;
    std::uint64_t rsrc_fork_offset = 0;
    std::uint64_t rsrc_fork_length = 0;
    std::uint32_t segment_number = 0;
    std::uint32_t segment_count = 0;
    std::uint8_t segment_id[16] = {};

    std::uint32_t data_checksum_type = 0;
    std::uint32_t data_checksum_size = 0;
    std::uint8_t data_checksum[128] = {};

    std::uint32_t rsrc_checksum_type = 0;
    std::uint32_t rsrc_checksum_size = 0;
    std::uint8_t rsrc_checksum[128] = {};

    std::uint64_t xml_offset = 0;
    std::uint64_t xml_length = 0;
    std::uint64_t reserved1 = 0;

    std::uint32_t checksum_type = 0;
    std::uint32_t checksum_size = 0;
    std::uint8_t checksum[128] = {};

    // Global logical sector ceiling mandated by the audit contract.
    //
    // The canonical UDIF koly layout has no SectorCount field; this component
    // reads the contract value from the reserved u64 at trailer offset 368
    // (the wire slot immediately after XmlLength, standard name reserved1,
    // zero in stock Apple images). When it is zero the engine falls back to
    // the union upper bound of all parsed mish table ranges.
    std::uint64_t sector_count = 0;
};

// One 40-byte mish block descriptor.
struct ChunkEntry {
    std::uint32_t type_raw = 0;
    std::uint32_t reserved = 0;
    std::uint64_t sector_offset = 0;    // Relative to MishTable::first_sector.
    std::uint64_t sector_count = 0;    // Logical 512-byte sectors covered.
    std::uint64_t compressed_offset = 0;  // Relative to DataFork start.
    std::uint64_t compressed_length = 0;

    // Derived values (valid_* flags stay false on uint64 overflow).
    bool logical_range_valid = false;
    std::uint64_t logical_start = 0;
    std::uint64_t logical_end = 0;

    bool physical_range_valid = false;
    std::uint64_t physical_end_relative = 0;  // compressed_offset+length

    bool expanded_bytes_valid = false;
    std::uint64_t expanded_bytes = 0;  // sector_count * 512

    double expansion_ratio = 0.0;      // expanded_bytes / compressed_length
};

// A parsed blkx/mish block table.
struct MishTable {
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint64_t first_sector = 0;  // FirstSectorNumber
    std::uint64_t sector_count = 0;  // Table-declared SectorCount
    std::uint32_t data_start = 0;    // DataStart
    std::uint32_t buffers_needed = 0;
    std::uint32_t number_of_chunks = 0;  // NumberOfBlockChunks
    std::uint32_t reserved = 0;
    std::uint8_t checksum[32] = {};

    std::size_t blob_size = 0;
    std::size_t source_data_index = 0;

    // Every fully available 40-byte descriptor, including the 0xFFFFFFFF
    // end marker when present.
    std::vector<ChunkEntry> entries;

    bool table_complete = false;  // Declared entry array fully present.
    bool end_marker_found = false;
    std::size_t end_marker_index = static_cast<std::size_t>(-1);
};

struct AuditOptions {
    // Reject a single chunk whose (sector_bytes / compressed_length) exceeds
    // this ratio. Set very high to disable the per-chunk ratio policy.
    double max_block_expansion_ratio = 1024.0;

    // Reject the aggregate (total sector bytes / total compressed bytes).
    double max_total_expansion_ratio = 1024.0;

    // Absolute cap on declared expanded bytes across all chunks; 0 disables.
    std::uint64_t max_total_expanded_bytes = 0;

    // Unknown chunk type tags are Errors when true, Warnings when false.
    bool strict_unknown_types = true;

    // When nonzero, forces the global koly.SectorCount bound instead of the
    // value read from the trailer / derived from the tables.
    std::uint64_t sector_count_override = 0;
};

struct AuditReport {
    std::size_t image_size = 0;
    bool trailer_parsed = false;
    bool audit_completed = false;  // Full pipeline (trailer + XML + mish).
    bool safe = false;             // True iff no Error-severity finding.

    std::vector<Finding> findings;
    KolyTrailer koly;
    std::vector<MishTable> tables;

    std::uint64_t sector_bound = 0;
    const char* sector_bound_source = "none";  // options|koly|derived|none
    bool sector_bound_valid = false;

    std::uint64_t total_expanded_bytes = 0;
    std::uint64_t total_compressed_bytes = 0;
    bool totals_overflow = false;
    double total_expansion_ratio = 0.0;

    std::size_t error_count() const;
    std::size_t warning_count() const;
    bool has(FindingCode code) const;
    const Finding* find(FindingCode code) const;
    std::vector<const Finding*> find_all(FindingCode code) const;
    std::string summary() const;
};

// Core entry point: audit an in-memory image. Never throws for malformed
// input; all structural problems are reported as Finding records.
AuditReport audit_image(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options = {});

AuditReport audit_image(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options = {});

// Reads the file fully (the static auditor only needs declared ranges and
// the small XML metadata, but the simple memory path keeps one code base).
AuditReport audit_file(const std::string& path,
                       const AuditOptions& options = {});

// Granular helpers exposed for integrations and unit tests.
KolyTrailer read_koly_trailer(const std::uint8_t* image, std::size_t size);

// Scans XML metadata for <data> blocks, base64-decodes them and returns the
// blkx tables whose decoded blob starts with the mish magic.
std::vector<MishTable> extract_mish_tables(const std::uint8_t* xml,
                                          std::size_t xml_len,
                                          std::vector<Finding>& findings,
                                          bool strict_unknown_types = true);

// Parses one binary mish blob (the decoded blkx <data> payload).
MishTable parse_mish_blob(const std::uint8_t* blob, std::size_t len,
                          std::vector<Finding>& findings,
                          bool strict_unknown_types = true,
                          std::uint64_t table_index = 0);

// Rendering helpers for the CLI and gateway logging.
std::string report_to_text(const AuditReport& report);
std::string report_to_json(const AuditReport& report);

}  // namespace udif_guard

#endif  // UDIF_GUARD_UDIF_GUARD_HPP

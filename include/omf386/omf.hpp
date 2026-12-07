// SPDX-License-Identifier: MIT
//
// omf386 - pure C++17 static vulnerability detector for Intel OMF-386
// (80386 Object Module Format) raw byte streams.
//
// The library parses OMF record frames in little-endian order, maintains the
// 1-based LNAMES / SEGDEF / GRPDEF / EXTDEF / PUBDEF tables, expands the
// recursive LIDATA repeat-block tree under strict depth and 64-bit checked
// arithmetic, tracks segment write intervals and FIXUPP patch intervals, and
// emits a structured list of vulnerabilities. It never materialises an
// unbounded LIDATA expansion and performs no heap allocation proportional to
// attacker-controlled repeat counts.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace omf386 {

/// Severity of a single finding.
enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3
};

/// Stable, machine-readable vulnerability codes. Every code has a stable
/// string form (see finding_code_name) used by the JSON CLI output.
enum class FindingCode : std::uint32_t {
    None = 0,

    // Frame / module structure
    EmptyInput,
    TruncatedFrameHeader,
    RecordLengthPastEof,
    BadChecksum,
    UnexpectedFirstRecord,
    UnexpectedLastRecord,
    TrailingBytes,
    RecordPayloadTruncated,

    // Name / definition tables
    NameIndexOutOfRange,
    SegmentIndexOutOfRange,
    GroupIndexOutOfRange,
    ExternalIndexOutOfRange,
    GroupMemberTypeInvalid,

    // LIDATA recursive expansion
    LidataMalformed,
    LidataDepthExceeded,
    LidataCountOverflow,
    LidataExpansionBomb,

    // Data writes into segments
    DataWriteOutOfSegment,
    DataOverlapWrite,

    // FIXUPP / relocation
    FixuppOrphan,
    FixuppUninitializedThread,
    FixuppIndexOutOfRange,
    FixuppMalformed,
    FixuppUnknownLocType,
    FixuppPatchOutOfData,
    FixuppPatchOverlap
};

/// One structured vulnerability / anomaly.
struct Finding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Error;
    /// Stable string such as "OMF_LIDATA_EXPANSION_BOMB".
    std::string code_name;
    /// Human-readable English description (safe to display / log).
    std::string message;
    /// 1-based ordinal of the record that triggered the finding (0 if global).
    std::uint32_t record_index = 0;
    /// Byte offset of the record frame start inside the input stream.
    std::size_t file_offset = 0;
    /// Record type byte (e.g. 0xA2 for LIDATA); -1 when not record-bound.
    int record_type = -1;
    /// Structured key/value details (numbers rendered as decimal strings).
    std::map<std::string, std::string> details;
};

/// Parsed LNAMES entry (1-based index is the vector position + 1).
struct NameEntry {
    std::uint32_t index = 0;
    std::string name;
    std::uint32_t record_index = 0;
};

/// Parsed SEGDEF / SEGDEF32 record.
struct SegmentDef {
    std::uint32_t index = 0;              ///< 1-based segment index
    std::uint32_t record_index = 0;
    std::uint8_t record_type = 0;         ///< 0x98 or 0x99
    std::uint8_t acbp = 0;                ///< raw ACBP byte
    std::uint8_t alignment = 0;           ///< A field, bits 7..5 (0..7)
    std::uint8_t combine = 0;             ///< C field, bits 4..2 (0..7)
    bool big = false;                     ///< B bit (bit 1): length extension / 4 GiB marker
    bool use32 = false;                    ///< P bit (bit 0): Use32 D/B descriptor bit
    bool is_segdef32 = false;             ///< record type 0x99 (4-byte length)
    std::uint64_t raw_length = 0;         ///< length field as stored
    std::uint64_t length = 0;              ///< effective declared segment length (bytes)
    std::uint32_t name_index = 0;
    std::uint32_t class_index = 0;
    std::uint32_t overlay_index = 0;
    std::string name;                     ///< resolved LNAMES segment name
    std::string class_name;               ///< resolved LNAMES class name
    bool has_extra_attr_byte = false;     ///< optional Rev.8 trailing attributes byte present
    std::uint8_t extra_attrs = 0;
};

/// Parsed GRPDEF record.
struct GroupDef {
    std::uint32_t index = 0;              ///< 1-based group index
    std::uint32_t record_index = 0;
    std::uint32_t name_index = 0;
    std::string name;                     ///< resolved LNAMES group name
    /// Segment indices of group components, each encoded as FF + index.
    std::vector<std::uint32_t> segment_indices;
    /// Raw component type bytes (normally 0xFF), parallel to segment_indices.
    std::vector<std::uint8_t> member_type_bytes;
};

/// Parsed EXTDEF / COMDEF external symbol (shared 1-based external index space).
struct ExternalSymbol {
    std::uint32_t index = 0;              ///< 1-based external name index
    std::string name;
    std::uint32_t record_index = 0;
    std::uint8_t record_type = 0;         ///< 0x8C EXTDEF or 0x8E COMDEF
};

/// One public symbol inside a PUBDEF / PUBDEF32 record.
struct PublicSymbol {
    std::string name;
    std::uint64_t offset = 0;
    std::uint32_t type_index = 0;
    std::uint32_t segment_index = 0;       ///< resolved base segment (when base group == 0)
};

/// Parsed PUBDEF / PUBDEF32 record.
struct PublicDef {
    std::uint32_t record_index = 0;
    std::uint8_t record_type = 0;        ///< 0x90 or 0x91
    std::uint32_t base_group_index = 0;   ///< 0 => base is a segment
    std::uint32_t base_segment_index = 0;
    std::uint64_t base_offset = 0;
    std::vector<PublicSymbol> symbols;
};

/// Definition of one thread slot (4 target + 4 frame slots per module).
struct ThreadSlotDef {
    bool defined = false;
    bool is_frame = false;                ///< false: target thread, true: frame thread
    std::uint8_t slot = 0;                ///< 0..3
    std::uint8_t method = 0;              ///< thread METHOD field (0..7)
    bool has_index = false;               ///< methods 0..2 carry an index
    std::uint32_t index = 0;             ///< SEGDEF / GRPDEF / EXTDEF index
    std::uint32_t record_index = 0;
};

/// One data write derived from LEDATA/LIDATA for segment interval tracking.
struct DataWrite {
    std::uint32_t record_index = 0;
    std::size_t file_offset = 0;
    std::uint8_t record_type = 0;
    bool is_lidata = false;
    std::uint32_t segment_index = 0;
    std::uint64_t offset = 0;             ///< segment-relative start offset
    std::uint64_t length = 0;             ///< raw LEDATA content or expanded LIDATA size
    std::uint64_t end = 0;                ///< offset + length (checked)
};

/// One explicit FIXUP patch interval inside the preceding data record.
struct PatchInterval {
    std::uint32_t fixupp_record_index = 0;
    std::uint32_t subrecord_index = 0;
    std::size_t file_offset = 0;
    std::uint32_t data_record_index = 0;  ///< attached preceding data record
    std::uint8_t loc_type = 0;            ///< raw LOC field (0..15)
    std::uint8_t mode = 0;                ///< M bit
    std::uint32_t location_offset = 0;    ///< 10-bit Data Record Offset
    std::uint32_t width = 0;              ///< target width in bytes: 1, 2, 4 or 6 (0=unknown)
    std::uint64_t end = 0;
    bool via_target_thread = false;
    bool via_frame_thread = false;
    std::uint8_t target_method = 0;
    std::uint8_t frame_method = 0;
    std::uint32_t target_index = 0;
    std::uint32_t frame_index = 0;
};

/// Tunable safety limits.
struct ScanOptions {
    /// Maximum recursive LIDATA DataBlock nesting depth (root block is depth 1).
    std::uint32_t max_lidata_depth = 64;
    /// Maximum exact expanded byte count of a single LIDATA root block before
    /// OMF_LIDATA_EXPANSION_BOMB is raised. Arithmetic stays 64-bit checked.
    std::uint64_t max_lidata_expanded_bytes = 64ull * 1024ull * 1024ull;
};

/// Complete result of scanning one OMF byte stream.
struct ScanReport {
    std::size_t total_bytes = 0;
    std::uint32_t record_count = 0;
    std::size_t trailing_bytes = 0;
    std::string source_name;              ///< file path when scanned from disk
    std::string io_error;                 ///< non-empty when scanFile could not read

    std::vector<Finding> findings;
    std::vector<NameEntry> names;
    std::vector<SegmentDef> segments;
    std::vector<GroupDef> groups;
    std::vector<ExternalSymbol> externals;
    std::vector<PublicDef> publics;
    std::vector<DataWrite> writes;
    std::vector<PatchInterval> patches;
    /// Thread table indexed [is_frame ? 1 : 0][slot 0..3].
    ThreadSlotDef threads[2][4] = {};

    /// True when no Error/Critical finding was emitted (stream is safe to load
    /// according to this detector's policy).
    bool clean() const;
    /// Number of findings at/above the given severity.
    std::size_t count_at_least(Severity severity) const;
    /// First finding with the given code, or nullptr.
    const Finding* find(FindingCode code) const;
    /// Stable JSON-1.0-ish serialization of the whole report.
    std::string to_json() const;
};

/// Scan an in-memory OMF byte stream. The input is never modified.
ScanReport scan_bytes(const std::uint8_t* data, std::size_t size,
                      const ScanOptions& options = ScanOptions{});

/// Convenience overload for contiguous byte containers.
ScanReport scan_bytes(const std::vector<std::uint8_t>& bytes,
                      const ScanOptions& options = ScanOptions{});

/// Read and scan an OMF file. If the file cannot be opened/read, the returned
/// report has io_error set and an OMF_EMPTY_INPUT-like finding.
ScanReport scan_file(const std::string& path,
                     const ScanOptions& options = ScanOptions{});

/// Stable string name for a finding code (e.g. "OMF_BAD_CHECKSUM").
const char* finding_code_name(FindingCode code);

/// Human label for a severity.
const char* severity_name(Severity severity);

/// Serialize a report to structured JSON (same format as the `omfscan` CLI).
std::string report_to_json(const ScanReport& report);

}  // namespace omf386

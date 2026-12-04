// SPDX-License-Identifier: MIT
//
// wim_audit - pre-parse structural security auditor for untrusted
// Microsoft WIM (MSWIM) images.
//
// The library is C++17, depends only on the standard library and is built
// as a static archive.  It is intended to be called by a system image
// security gateway *before* any WIM unpacking/parsing code runs.
//
// The auditor never decompresses image payloads and never trusts a single
// declared length: every on-disk range is checked with overflow-safe
// arithmetic against the actual input size, physical regions are checked
// for overlap/alias conflicts, compressed chunk tables are validated
// geometrically with expansion-policy checks, and the DIRENTRY necklace
// linked lists (liSubdirOffset) are walked with explicit cycle detection.
//
// Every Finding carries a precise, file-relative byte `offset` that anchors
// the offending field/record (see the per-code notes in wim_audit.cpp).

#ifndef WIM_AUDIT_WIM_AUDIT_H
#define WIM_AUDIT_WIM_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wim_audit {

// Severity of a finding.  Only `Error` findings make AuditReport::valid
// false; warnings/info are retained for diagnostics.
enum class Severity : std::uint8_t {
    Error = 0,
    Warning = 1,
    Info = 2,
};

// Stable violation codes.  The numeric values are part of the public API.
enum class Code : std::uint32_t {
    None = 0,

    // Input / header-level problems.
    IoReadFailed = 100,        // could not read the image file
    HeaderTruncated = 101,     // fewer than 208 bytes available
    BadMagic = 102,            // WIM magic at offset 0 is not "MSWIM\\0\\0\\0"
    BadHeaderSize = 103,       // cbSize at 0x08 is not 208
    BadChunkSize = 104,        // dwCompressionSize at 0x14 is invalid

    // Lookup table problems.
    LookupTableMissing = 110,  // rhOffsetTable descriptor is empty/absent
    LookupTableSize = 111,     // rhOffsetTable stored size is not a multiple of 50
    LookupTableCompressed = 112, // offset table itself is compressed (raw audit unsupported)
    LookupEntryTruncated = 113, // a 50-byte lookup record is not fully inside the table

    // Physical range / alias problems.
    RangeWrap = 120,           // offset + stored_size wraps uint64
    RangeTruncated = 121,      // declared range extends past end of input
    RegionOverlap = 122,       // two declared physical regions overlap/alias

    // Compressed resource chunk table problems.
    ChunkTableTruncated = 130, // declared chunk count/table does not fit the resource
    ChunkOffsetRegression = 131, // chunk offsets are not monotonic non-decreasing
    ChunkOffsetOutOfRange = 132, // a chunk offset lies outside its resource
    DecompressionBomb = 133,   // declared expansion ratio/size exceeds policy

    // Metadata DIRENTRY necklace problems.
    DirectoryEntryTruncated = 140, // DIRENTRY fixed header/record exceeds section
    DirectoryEntryLength = 141,    // liLength is smaller than the fixed header or out of section
    DirectoryNameOverrun = 142,    // wFileNameLength runs past liLength
    DirectorySubdirOutOfBounds = 143, // liSubdirOffset points outside the metadata section
    DirectoryCycle = 144,          // liSubdirOffset forms a directory loop
    DirectoryAlias = 145,           // two directories share the same child necklace
    DirectoryWalkLimit = 146,       // internal safety cap reached while walking

    AuditInternal = 199,           // should never happen
};

// Tunable audit policy.  Defaults are deliberately generous for legitimate
// images while still rejecting structural attacks; gateways may tighten
// them for untrusted tenants.
struct AuditOptions {
    // Reject a compressed resource whose declared uncompressed size is more
    // than this many times its on-disk stored size (0 disables the ratio
    // check).  Real chunked WIM resources stay well below a few thousand
    // even for all-zero data; 100000 leaves ample margin.
    std::uint64_t max_expansion_ratio = 100000;

    // Absolute cap on a single resource's declared uncompressed size.
    // 64 GiB is far above any single pre-parse audit allocation policy.
    std::uint64_t max_uncompressed_bytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;

    // Sanity ceiling for dwCompressionSize (a u32 power of two).
    std::uint32_t max_chunk_size = 256u * 1024u * 1024u;

    // Maximum DIRENTRY recursion depth / record count while walking one
    // metadata section (defense against pathological crafted trees).
    std::uint32_t max_directory_depth = 256;
    std::uint64_t max_directory_records = 5'000'000;

    bool check_overlaps = true;
    bool check_chunks = true;
    bool check_directories = true;
};

// One precise violation/observation.
struct Finding {
    Code code = Code::None;
    Severity severity = Severity::Error;

    // Primary anchor: file-relative byte offset of the offending field or
    // record.  For EOF/truncation anchors this is the end-of-input offset.
    std::uint64_t offset = 0;

    // Secondary anchor (e.g. the earlier region an overlapping record
    // aliases), or 0 when not applicable.
    std::uint64_t related_offset = 0;

    // Lookup-table entry index or DIRENTRY ordinal, when applicable.
    std::uint64_t record_index = 0;

    // Human-readable, self-contained description (English; stable enough
    // for log matching together with `code_name`).
    std::string message;
};

// Parsed 24-byte RESHDR_DISK_SHORT descriptor as found in the header and
// as the prefix of every 50-byte lookup table record.
struct ReshdrInfo {
    std::uint64_t offset = 0;          // le64 physical file offset
    std::uint64_t stored_size = 0;      // low 56 bits of size_and_flags
    std::uint64_t original_size = 0;    // le64 uncompressed size
    std::uint8_t flags = 0;            // RESHDR_FLAG_* byte
    bool present = false;              // stored_size != 0
};

// Parsed WIMHeader (208 bytes).
struct HeaderInfo {
    std::uint8_t magic[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    std::uint32_t header_size = 0;      // cbSize, expected 208
    std::uint32_t version = 0;         // dwVersion, e.g. 0x00010D00 (1.13)
    std::uint32_t flags = 0;            // dwFlags
    std::uint32_t chunk_size = 0;      // dwCompressionSize (0 = uncompressed)
    std::uint8_t guid[16] = {0};
    std::uint16_t part_number = 0;
    std::uint16_t total_parts = 0;
    std::uint32_t image_count = 0;

    // The four header resource descriptors at 0x30 / 0x48 / 0x60 / 0x78.
    ReshdrInfo rh_offset_table;
    ReshdrInfo rh_xml_data;
    ReshdrInfo rh_boot_metadata;
    ReshdrInfo rh_integrity;
};

// One parsed Lookup Table record (RESHDR_DISK, 50 packed bytes).
struct ResourceInfo {
    std::uint32_t lookup_index = 0;    // index in the lookup table
    std::uint64_t record_file_offset = 0; // file offset of the 50-byte record
    std::uint64_t offset = 0;          // physical resource offset
    std::uint64_t stored_size = 0;     // 56-bit compressed/on-disk size
    std::uint64_t original_size = 0;   // uncompressed size
    std::uint8_t flags = 0;
    std::uint16_t part_number = 0;
    std::uint32_t ref_count = 0;
    bool free_entry = false;           // RESHDR_FLAG_FREE (0x01)
    bool is_metadata = false;          // RESHDR_FLAG_METADATA (0x02)
    bool compressed = false;           // RESHDR_FLAG_COMPRESSED (0x04)
};

// Complete audit result.
struct AuditReport {
    // True iff no Error-severity finding was produced.  This is the gateway
    // pass/fail predicate.
    bool valid = false;
    std::uint64_t file_size = 0;

    HeaderInfo header;
    std::vector<ResourceInfo> resources;
    std::vector<Finding> findings;

    // Number of uncompressed metadata sections whose DIRENTRY necklaces
    // were fully walked.
    std::uint64_t directory_sections_parsed = 0;

    // Convenience predicates.
    bool has(Code code) const;
    const Finding* find(Code code) const;
    std::size_t count(Code code) const;

    // Human-readable multi-line report with hex offsets.
    std::string to_text() const;

    // Machine-readable JSON (no external dependency).
    std::string to_json() const;
};

// Audit an in-memory image.  `data` may be null only when size is 0.
// This is the primary entry point for a gateway that has already buffered
// the untrusted image.
AuditReport audit_buffer(const std::uint8_t* data,
                         std::size_t size,
                         const AuditOptions& options = AuditOptions{});

// Convenience overload for a byte vector.
AuditReport audit_bytes(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options = AuditOptions{});

// Read and audit an image file.  Read/IO failures are reported as
// Code::IoReadFailed (report.valid == false); the caller does not need to
// handle exceptions from this function.
AuditReport audit_file(const std::string& path,
                       const AuditOptions& options = AuditOptions{});

// Stable textual names for codes / severities (used by JSON and CLI).
const char* code_to_string(Code code);
const char* severity_to_string(Severity severity);

// Format an offset as "0x%016llx" style string (without relying on iomanip
// in callers).
std::string format_offset(std::uint64_t offset);

}  // namespace wim_audit

#endif  // WIM_AUDIT_WIM_AUDIT_H

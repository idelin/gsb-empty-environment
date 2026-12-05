// SPDX-License-Identifier: MIT
//
// iso9660_scan: importable C++17 static analysis library for raw ISO 9660
// (ECMA-119) / Rock Ridge (SUSP, RRIP) disc-image byte buffers.
//
// The library is header-independent of any third party: it only uses the
// C++17 standard library.  Parsing is fully bounds-checked; malformed or
// adversarial images must never crash the caller.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace iso9660scan {

inline constexpr const char* kLibraryVersion = "1.0.0";
inline constexpr std::uint32_t kDefaultSectorSize = 2048;
inline constexpr std::uint32_t kVolumeDescriptorStartLba = 16;

// Stable rule identifiers reported in Finding::rule.  Hosts should switch on
// these strings rather than on localized titles.
namespace rule {
inline constexpr const char* kTruncatedImage = "ISO9660-TRUNCATED-IMAGE";
inline constexpr const char* kNoVolumeDescriptor = "ISO9660-NO-VOLUME-DESCRIPTOR";
inline constexpr const char* kVdBadMagic = "ISO9660-VD-BAD-MAGIC";
inline constexpr const char* kVdTruncated = "ISO9660-VD-TRUNCATED";
inline constexpr const char* kEndianMismatch = "ISO9660-ENDIAN-MISMATCH";
inline constexpr const char* kPathTableTruncated = "ISO9660-PATHTABLE-TRUNCATED";
inline constexpr const char* kPathTableMalformed = "ISO9660-PATHTABLE-MALFORMED";
inline constexpr const char* kPathTableConflict = "ISO9660-PATHTABLE-ENDIAN-CONFLICT";
inline constexpr const char* kPathTableBadParent = "ISO9660-PATHTABLE-BAD-PARENT";
inline constexpr const char* kDirRecordMalformed = "ISO9660-DIR-RECORD-MALFORMED";
inline constexpr const char* kDirStreamOob = "ISO9660-DIR-STREAM-OOB";
inline constexpr const char* kExtentOob = "ISO9660-EXTENT-OOB";
inline constexpr const char* kIntegerOverflow = "ISO9660-INTEGER-OVERFLOW";
inline constexpr const char* kCeOob = "ISO9660-CE-OOB";
inline constexpr const char* kCeCycle = "ISO9660-CE-CYCLE";
inline constexpr const char* kSuspMalformed = "ISO9660-SUSP-MALFORMED";
inline constexpr const char* kRelocCycle = "ISO9660-RELOC-CYCLE";
inline constexpr const char* kDirGraphCycle = "ISO9660-DIR-GRAPH-CYCLE";
inline constexpr const char* kSectorOverlap = "ISO9660-SECTOR-OVERLAP";
inline constexpr const char* kNmNulInjection = "ISO9660-NM-NUL-INJECTION";
inline constexpr const char* kNmPathEscape = "ISO9660-NM-PATH-ESCAPE";
inline constexpr const char* kSlNulInjection = "ISO9660-SL-NUL-INJECTION";
inline constexpr const char* kSlPathEscape = "ISO9660-SL-PATH-ESCAPE";
inline constexpr const char* kSlParentRef = "ISO9660-SL-PARENT-REF";
inline constexpr const char* kScanBudget = "ISO9660-SCAN-BUDGET";
inline constexpr const char* kBlockSizeUnusual = "ISO9660-BLOCK-SIZE-UNUSUAL";
inline constexpr const char* kInternalError = "ISO9660-INTERNAL-ERROR";
inline constexpr const char* kFileReadError = "ISO9660-FILE-READ-ERROR";
}  // namespace rule

enum class Severity : int {
    Info = 0,
    Low = 1,
    Medium = 2,
    High = 3,
    Critical = 4,
};

const char* severity_name(Severity severity);

// Precise localization of a finding inside the image or the parsed model.
struct SourceLocation {
    std::string label;  // human readable description, e.g. "PVD @LBA16"
    std::string path;   // best-effort logical ISO/Rock-Ridge path

    std::uint64_t image_offset = 0;  // absolute byte offset in the buffer
    std::uint32_t lba = 0;           // logical block address when applicable
    std::uint32_t record_index = 0;  // 0-based record/entry index in its stream

    bool has_offset = false;
    bool has_lba = false;

    SourceLocation() = default;
    SourceLocation(std::string label_text) : label(std::move(label_text)) {}

    SourceLocation& set_offset(std::uint64_t offset) {
        image_offset = offset;
        has_offset = true;
        return *this;
    }
    SourceLocation& set_lba(std::uint32_t block) {
        lba = block;
        has_lba = true;
        return *this;
    }
    SourceLocation& set_path(std::string path_text) {
        path = std::move(path_text);
        return *this;
    }
    SourceLocation& set_record_index(std::uint32_t index) {
        record_index = index;
        return *this;
    }
};

struct Finding {
    std::string rule;
    Severity severity = Severity::Medium;
    std::string title;
    std::string detail;
    std::vector<SourceLocation> locations;
    std::vector<std::pair<std::string, std::string>> evidence;

    Finding() = default;
    Finding(std::string rule_id, Severity severity_value, std::string title_text,
            std::string detail_text = {})
        : rule(std::move(rule_id)),
          severity(severity_value),
          title(std::move(title_text)),
          detail(std::move(detail_text)) {}

    Finding& add_location(SourceLocation location) {
        locations.push_back(std::move(location));
        return *this;
    }
    Finding& add_evidence(std::string key, std::string value) {
        evidence.emplace_back(std::move(key), std::move(value));
        return *this;
    }
};

struct ScanOptions {
    // CD-ROM raw sector size used for every LBA -> byte offset mapping.
    std::uint32_t sector_size = kDefaultSectorSize;

    // Defensive caps.  Cycle detection is the primary termination guarantee;
    // these caps bound work on pathologically large non-cyclic structures.
    std::size_t max_directory_depth = 4096;
    std::size_t max_directory_records = 500000;
    std::size_t max_susp_entries = 500000;
    std::size_t max_ce_hops = 1024;
    std::size_t max_vd_descriptors = 64;
    std::size_t max_findings_per_rule = 500;

    bool follow_ce_continuation = true;
    bool analyze_sector_overlap = true;
    bool parse_supplementary_volume = true;
};

// Summary of one parsed volume descriptor (PVD/SVD).
struct VolumeInfo {
    std::uint8_t type_code = 0;  // 1 = PVD, 2 = SVD
    std::uint32_t lba = kVolumeDescriptorStartLba;
    std::uint64_t offset = 0;
    std::string standard_id;  // "CD001"
    std::uint8_t version = 0;
    std::string volume_id;

    std::uint16_t logical_block_size_le = kDefaultSectorSize;
    std::uint16_t logical_block_size_be = kDefaultSectorSize;
    std::uint32_t volume_space_size_le = 0;
    std::uint32_t volume_space_size_be = 0;
    std::uint32_t path_table_size_le = 0;
    std::uint32_t path_table_size_be = 0;

    std::uint32_t type_l_path_table_lba = 0;
    std::uint32_t type_m_path_table_lba = 0;
    std::uint32_t root_lba = 0;
    std::uint32_t root_data_length = 0;

    bool dual_endian_consistent = true;
};

struct ScanResult {
    bool scanned = false;              // entry point ran to completion
    bool iso9660_detected = false;    // at least one CD001 volume descriptor
    std::uint32_t sector_size = kDefaultSectorSize;
    std::size_t image_size = 0;

    std::vector<VolumeInfo> volumes;
    std::vector<Finding> findings;

    // Parser coverage counters (useful for hosts and self-tests).
    std::size_t volume_descriptors = 0;
    std::size_t path_table_records = 0;
    std::size_t directory_records_parsed = 0;
    std::size_t susp_entries_parsed = 0;
    std::size_t ce_entries_found = 0;
    std::size_t ce_windows_expanded = 0;
    std::size_t nm_entries_found = 0;
    std::size_t sl_entries_found = 0;
    std::size_t cl_entries_found = 0;
    std::size_t pl_entries_found = 0;
    std::size_t re_entries_found = 0;
    std::size_t directories_visited = 0;
    bool truncated_by_budget = false;

    std::size_t count_rule(const std::string& rule_id) const;
    std::size_t count_severity(Severity severity) const;
    bool has_rule(const std::string& rule_id) const;
    bool has_severity_at_least(Severity minimum) const;
    const Finding* first(const std::string& rule_id) const;

    // True when no finding of Medium or above was emitted.
    bool clean() const;

    std::string report_text() const;
    std::string to_json() const;
};

// Scan a raw image buffer.  The buffer must remain alive for the duration of
// the call (the scan is synchronous and never retains the pointer).
ScanResult scan_buffer(const std::uint8_t* data, std::size_t size,
                       const ScanOptions& options = {});

// Convenience overloads.
ScanResult scan_bytes(const std::vector<std::uint8_t>& image,
                     const ScanOptions& options = {});

// Reads a file into memory and scans it.  Returns a result with
// scanned == false when the file cannot be opened.
ScanResult scan_file(const std::string& path, const ScanOptions& options = {});

}  // namespace iso9660scan

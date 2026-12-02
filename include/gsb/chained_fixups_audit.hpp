// SPDX-License-Identifier: MIT
//
// chained_fixups_audit.hpp - Offline auditor for 64-bit little-endian Mach-O
// binaries carrying an LC_DYLD_CHAINED_FIXUPS payload.
//
// The library is pure C++17 with no third-party dependencies. It parses the
// Mach-O header, all LC_SEGMENT_64 / LC_DYLD_CHAINED_FIXUPS load commands and
// the __LINKEDIT chain-data blob, decodes the fixups header, the three import
// table formats and the dyld_chained_starts_in_image /
// dyld_chained_starts_in_segment structures, then walks every 64-bit
// chained pointer chain while enforcing the bounds and integrity checks used
// by the static audit pipeline.
//
// The decoder accepts both the historical on-disk pointer-format numbering
// (DYLD_CHAINED_PTR_64 == 0, DYLD_CHAINED_PTR_64_OFFSET == 1,
// DYLD_CHAINED_PTR_ARM64E == 5) and the revised enumeration shipped with the
// current macOS SDK header (DYLD_CHAINED_PTR_ARM64E == 1,
// DYLD_CHAINED_PTR_64 == 2, DYLD_CHAINED_PTR_64_OFFSET == 6,
// DYLD_CHAINED_PTR_ARM64E_USERLAND24 == 12). The raw value 1 is ambiguous
// between the two tables and is resolved with the Mach-O cputype hint.

#ifndef GSB_CHAINED_FIXUPS_AUDIT_HPP
#define GSB_CHAINED_FIXUPS_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb::chained_audit {

// --- Mach-O constants (little-endian 64-bit slice) -----------------------

constexpr uint32_t kMachOMagic64 = 0xfeedfacfu;   // MH_MAGIC_64 (LE on disk)
constexpr uint32_t kMachOMagic64Swap = 0xcffaedfeu; // MH_CIGAM_64 (big-endian)
constexpr uint32_t kFatMagicBE = 0xcafebabeu;     // FAT_MAGIC (big-endian on disk)
constexpr uint32_t kFatMagic64BE = 0xcafebabfu;   // FAT_MAGIC_64

constexpr uint32_t kLoadSegment64 = 0x19u;
constexpr uint32_t kLoadDyldChainedFixups = 0x80000034u;

constexpr int32_t kCpuTypeX8664 = 0x01000007;
constexpr int32_t kCpuTypeArm64 = 0x0100000c;

constexpr uint16_t kPageStartNone = 0xffffu; // DYLD_CHAINED_PTR_START_NONE
constexpr uint16_t kPageStartMulti = 0x8000u; // DYLD_CHAINED_PTR_START_MULTI / LAST

// dyld_chained_fixups_header.imports_format
constexpr uint32_t kImportFormatDefault = 1;       // DYLD_CHAINED_IMPORT
constexpr uint32_t kImportFormatAddend = 2;       // DYLD_CHAINED_IMPORT_ADDEND
constexpr uint32_t kImportFormatAddend64 = 3;      // DYLD_CHAINED_IMPORT_ADDEND64

// dyld_chained_fixups_header.symbols_format
constexpr uint32_t kSymbolsFormatUncompressed = 0;
constexpr uint32_t kSymbolsFormatZlib = 1;

constexpr uint32_t kPageSize4K = 0x1000u;
constexpr uint32_t kPageSize16K = 0x4000u;

// --- Pointer format taxonomy ----------------------------------------------

enum class PtrFormatFamily {
    kUnknown = 0,
    kPtr64Vm,          // DYLD_CHAINED_PTR_64: 64-bit rebase/bind layout,
                       // 12-bit next in 4-byte units, target is a full VM addr
    kPtr64Offset,      // DYLD_CHAINED_PTR_64_OFFSET: same bit layout, target is
                       // an offset relative to the Mach-O image base (__TEXT)
    kArm64e,           // DYLD_CHAINED_PTR_ARM64E: arm64e rebase/bind layout,
                       // 11-bit next in 8-byte units, 16-bit bind ordinal
    kArm64eUserland24  // DYLD_CHAINED_PTR_ARM64E_USERLAND24: arm64e geometry,
                        // 24-bit bind ordinal
};

struct PointerFormatInfo {
    uint16_t raw = 0;
    PtrFormatFamily family = PtrFormatFamily::kUnknown;
    const char* name = "UNKNOWN";
    uint32_t nextBits = 0;       // 12 for the 64-bit layouts, 11 for arm64e
    uint32_t strideBytes = 0;    // multiplier for the next field
};

// Resolve a raw dyld_chained_starts_in_segment.pointer_format value.
// cputype is the Mach-O header cputype (CPU_TYPE_X86_64 / CPU_TYPE_ARM64) and
// disambiguates the legacy/new numeric collision for raw value 1.
PointerFormatInfo resolvePointerFormat(uint16_t raw, int32_t cputype);

// --- Findings --------------------------------------------------------------

enum class IssueSeverity { kInfo, kWarning, kError };

enum class IssueCode {
    kNone = 0,
    kFileTooSmall,
    kBadMachOMagic,
    kBigEndianUnsupported,
    kFatBinaryUseAuditFile,
    kLoadCommandsTruncated,
    kLoadCommandOverflow,
    kSegmentCommandTruncated,
    kSegmentFileRangeOutOfBounds,
    kFixupsCommandMissing,
    kFixupsBlobOutOfFile,
    kFixupsHeaderTruncated,
    kFixupsVersionUnsupported,
    kOffsetOverflow32,
    kInternalOffsetOutOfBlob,
    kImportsFormatUnsupported,
    kSymbolsFormatCompressed,
    kImportTableTruncated,
    kImportEntryTruncated,
    kImportNameOffsetOutOfRange,
    kImportNameTruncated,
    kStartsImageTruncated,
    kSegmentInfoOffsetOutOfRange,
    kStartsSegmentTruncated,
    kSegmentIndexOutOfRange,
    kPageOutsideSegmentFile,
    kBadPageSize,
    kUnsupportedPointerFormat,
    kPageStartOffsetOutOfPage,
    kMultiStartMalformed,
    kChainEntryOutOfFile,
    kNextStepLeavesPage,
    kNextStepLeavesSegmentFile,
    kBackwardOrZeroStep,
    kChainLoopDetected,
    kChainStepLimitExceeded,
    kFixupSlotInTextSegment,
    kFixupSlotInReadOnlySegment,
    kBindOrdinalOutOfRange,
    kRebaseTargetOutsideSegments,
    kFileReadError
};

struct Issue {
    IssueCode code = IssueCode::kNone;
    IssueSeverity severity = IssueSeverity::kError;
    std::string message;
    uint64_t fileOffset = 0;      // Relevant absolute file offset.
    uint32_t segmentIndex = UINT32_MAX;
    std::string segmentName;
    uint32_t pageIndex = UINT32_MAX;
    uint64_t slotFileOffset = 0;  // Chain slot being decoded/written.
    uint64_t slotVmAddress = 0;   // Unslid VM address of the chain slot.
    uint64_t detail = 0;           // Code-specific value (ordinal/target/next).
};

const char* issueCodeName(IssueCode code);
const char* issueSeverityName(IssueSeverity severity);

// --- Decoded structures ----------------------------------------------------

struct SegmentInfo {
    std::string name;             // segname, e.g. "__TEXT"
    uint64_t vmAddr = 0;          // segment_command_64.vmaddr (unslid)
    uint64_t vmSize = 0;
    uint64_t fileOff = 0;        // segment_command_64.fileoff
    uint64_t fileSize = 0;       // segment_command_64.filesize
    uint32_t maxProt = 0;
    uint32_t initProt = 0;
    uint32_t nsects = 0;
};

struct FixupsHeaderInfo {
    uint32_t fixupsVersion = 0;
    uint32_t startsOffset = 0;    // relative to the fixups header / blob start
    uint32_t importsOffset = 0;
    uint32_t symbolsOffset = 0;
    uint32_t importsCount = 0;
    uint32_t importsFormat = 0;
    uint32_t symbolsFormat = 0;
    uint64_t dataOffset = 0;      // LC_DYLD_CHAINED_FIXUPS dataoff
    uint64_t dataSize = 0;        // LC_DYLD_CHAINED_FIXUPS datasize
};

struct ImportInfo {
    uint32_t index = 0;
    uint32_t libOrdinal = 0;      // Raw lib_ordinal field (8 or 16 bits).
    bool weakImport = false;
    uint32_t nameOffset = 0;       // Offset relative to the symbols pool.
    std::string name;             // NUL-terminated symbol name (when valid).
    uint32_t entrySize = 0;       // 4, 8 or 16 bytes.
    bool hasAddend = false;
    int64_t addend = 0;           // Decoded addend (sign-extended where narrow).
};

struct ChainEntryInfo {
    uint64_t fileOffset = 0;       // File offset of the 64-bit chain word.
    uint64_t vmAddress = 0;       // Unslid VM address of the slot.
    uint64_t raw = 0;             // Raw 64-bit little-endian word.
    bool bind = false;
    bool auth = false;             // ARM64E authenticated bit (bit 63).
    uint32_t next = 0;            // Decoded 11/12-bit next field.
    uint32_t strideBytes = 0;     // 4 or 8.
    uint64_t nextFileOffset = 0;   // Slot reached after applying next.
    uint16_t diversity = 0;        // ARM64E auth diversity (bits 32..47).
    uint8_t key = 0;               // ARM64E auth key (bits 49..50).
    bool addressDiversified = false; // ARM64E auth addrDiv bit (bit 48).

    // bind payload
    uint64_t ordinal = 0;         // Import ordinal (16/24 bit depending format).
    int64_t addend = 0;            // 8-bit (64 layout) or 19-bit signed (arm64e).

    // rebase payload
    uint64_t targetEncoded = 0;    // Reconstructed target/high8 field.
    uint8_t high8 = 0;
    uint64_t targetVmAddress = 0;  // Resolved address checked against segments.
    bool targetInMappedSegment = false;
};

struct ChainPageResult {
    uint32_t segmentIndex = UINT32_MAX;
    std::string segmentName;
    uint32_t pageIndex = 0;
    uint32_t pageSize = 0;
    uint16_t pointerFormatRaw = 0;
    PtrFormatFamily family = PtrFormatFamily::kUnknown;
    uint16_t pageStartRaw = 0;     // Raw page_start[] entry.
    bool multiStart = false;        // DYLD_CHAINED_PTR_START_MULTI sub-chain.
    uint64_t pageFileOffset = 0;
    uint64_t firstSlotFileOffset = 0;
    uint64_t firstSlotVmAddress = 0;
    bool terminatedByNextZero = false;
    uint32_t entriesDecoded = 0;
    std::vector<ChainEntryInfo> entries;
};

struct AuditOptions {
    // Maximum number of entries followed in a single chain; the hard guard
    // against a crafted non-terminating chain causing an analysis loop.
    uint64_t maxChainStepsPerPage = 200000;
    // Retain every decoded entry in AuditReport::chains. Disable for very
    // large images when only findings/summaries are needed.
    bool collectEntries = true;
    // Accept the historical pointer-format numeric values in addition to the
    // current SDK enumeration.
    bool acceptClassicNumbering = true;
};

struct AuditReport {
    std::string source;
    bool validThinMachO64 = false;
    uint32_t cputype = 0;
    uint32_t cpusubtype = 0;
    uint32_t filetype = 0;
    uint32_t ncmds = 0;
    bool hasChainedFixups = false;

    FixupsHeaderInfo fixups;
    std::vector<SegmentInfo> segments;
    std::vector<ImportInfo> imports;
    std::vector<ChainPageResult> chains;
    std::vector<Issue> issues;

    uint64_t pagesWalked = 0;
    uint64_t totalChainEntries = 0;

    bool hasErrors() const;
    bool hasWarnings() const;
    size_t errorCount() const;
    size_t warningCount() const;
    const Issue* findFirst(IssueCode code) const;
    bool hasIssue(IssueCode code) const;
    std::string oneLineSummary() const;
};

// Audit one thin 64-bit little-endian Mach-O image held in memory. The pointer
// must remain valid for the duration of the call only; the returned report
// owns all decoded strings and values.
AuditReport auditMachO(const uint8_t* data, size_t size,
                       const AuditOptions& options = AuditOptions{});

// Convenience overload for a contiguous byte buffer.
AuditReport auditMachO(const std::vector<uint8_t>& bytes,
                       const AuditOptions& options = AuditOptions{});

// Read a Mach-O file from disk. Thin images yield one report; fat/universal
// binaries yield one report per 64-bit slice (and 32-bit slices are reported
// as unsupported big-endian/non-64 images where applicable). On an I/O error
// the returned vector contains a single report carrying kFileReadError.
std::vector<AuditReport> auditMachOFile(const std::string& path,
                                       const AuditOptions& options = AuditOptions{});

// Render a human-readable audit report (used by the CLI and diagnostics).
std::string formatReport(const AuditReport& report);

} // namespace gsb::chained_audit

#endif // GSB_CHAINED_FIXUPS_AUDIT_HPP

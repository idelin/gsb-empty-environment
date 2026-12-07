// vdi_audit.hpp - Static acceptance checker for Oracle VDI (VirtualBox VDI v1.1)
// disk images used by the image repository intake service.
//
// C++17, standard library only. No network, no external dependencies.

#ifndef VDI_AUDIT_VDI_AUDIT_HPP
#define VDI_AUDIT_VDI_AUDIT_HPP

#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include <map>

namespace vdi_audit {

// ---------------------------------------------------------------------------
// Format constants (Oracle VDI / VirtualBox VDI v1.1, little-endian on disk)
// ---------------------------------------------------------------------------

constexpr std::uint32_t kVdiSignatureMagic = 0xBEDA107Fu; // u32Signature field
constexpr std::uint32_t kVdiVersion11      = 0x00010001u; // (major << 16) | minor
constexpr std::uint32_t kVdiHeaderSize     = 512u;
constexpr std::uint32_t kVdiFileInfoSize   = 64u;
constexpr std::uint32_t kVdiCommentSize    = 256u;
constexpr std::uint32_t kVdiBatFree        = 0xFFFFFFFFu; // unallocated BAT entry
constexpr std::uint32_t kVdiBlockAlignment = 4096u;

// On-disk field offsets inside the 512-byte header (packed layout).
constexpr std::size_t kOffFileInfo        = 0;
constexpr std::size_t kOffSignature      = 64;
constexpr std::size_t kOffVersion         = 68;
constexpr std::size_t kOffHeaderSize      = 72;
constexpr std::size_t kOffImageType       = 76;
constexpr std::size_t kOffImageFlags       = 80;
constexpr std::size_t kOffComment         = 84;
constexpr std::size_t kOffBlocksOffset    = 340; // offBlocks (BAT offset)
constexpr std::size_t kOffDataOffset      = 344; // offData  (data area offset)
constexpr std::size_t kOffCylinders       = 348;
constexpr std::size_t kOffHeads           = 352;
constexpr std::size_t kOffSectors         = 356;
constexpr std::size_t kOffDiskSize        = 360; // u64
constexpr std::size_t kOffBlockSize       = 368;
constexpr std::size_t kOffBlocksInHdd     = 372; // cBlocks (logical block count)
constexpr std::size_t kOffBlocksAllocated = 376;
constexpr std::size_t kOffUuidCreate      = 380;
constexpr std::size_t kOffUuidModifier    = 396;
constexpr std::size_t kOffUuidLink         = 412;
constexpr std::size_t kOffUuidParent      = 428;

// Canonical 64-byte szFileInfo prefix.
extern const char* const kVdiFileInfoMagic; // "<<< Oracle VM VirtualBox Disk Image >>>\n"

// VDI image types (u32ImageType).
enum class ImageType : std::uint32_t {
    kUnknown      = 0,
    kNormal       = 1, // dynamically growing image
    kStatic       = 2, // fixed / pre-allocated image
    kDifferencing = 3, // differencing (snapshot) image
    kCustom       = 4,
};

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

enum class Severity {
    kInfo,    // informational, does not affect verdict
    kWarning, // suspicious but not necessarily fatal (e.g. BAT alias)
    kError,   // violates the intake contract; image must be blocked
};

// Stable machine-readable finding identifiers. Strings produced by codeName()
// are part of the service contract and must not be renamed casually.
enum class Code {
    kOk = 0,

    // File / container
    kFileUnreadable,        // cannot open or stat the image
    kFileTooSmall,          // shorter than the 512-byte header
    kHeaderReadFailed,      // short read while loading header/BAT

    // Header magic / version
    kBadFileInfoMagic,      // szFileInfo prefix mismatch
    kBadSignature,          // u32Signature != 0xBEDA107F
    kUnsupportedVersion,     // u32Version != 1.1 (0x00010001)
    kBadHeaderSize,         // u32HeaderSize < 512 or != expected layout size
    kUnknownImageType,      // image type outside known VDI types (warning)

    // Geometry
    kGeometryZeroField,     // blockSize / blocksInHdd / diskSize is zero
    kGeometryProductOverflow, // checked blocksInHdd * blockSize overflowed u64
    kGeometryDiskConflict,  // blocksInHdd*blockSize contradicts diskSize (wrap/ceil)
    kGeometryBlockSizeOdd,  // blockSize not a power-of-two / sector aligned (warning)
    kGeometryChsMismatch,   // CHS geometry product disagrees with diskSize (warning)
    kAllocatedCountInvalid, // blocksAllocated > blocksInHdd
    kAllocatedCountMismatch,// header count != non-free BAT entries (warning)
    kBatTooLarge,           // BAT entry count exceeds configured safety cap

    // Region layout
    kRegionHeaderBatOverlap,
    kRegionHeaderDataOverlap,
    kRegionBatDataOverlap,   // offBlocks region intersects offData region
    kRegionBatTruncated,     // BAT region extends past end of file
    kRegionDataTruncated,    // declared data region extends past end of file

    // Block allocation map
    kBatEntryOutOfBounds,   // physical block number outside declared/data bounds
    kBatAlias,              // two or more logical blocks -> same physical block (warning)

    // Snapshot dependency graph
    kChainNullCreateUuid,   // image has all-zero uuidCreate
    kChainDuplicateUuid,    // two chain files share uuidCreate
    kChainReferenceMissing, // uuidParent/uuidLink target not present in chain set
    kChainCycle,            // circular dependency detected
    kChainDepthExceeded,    // dependency chain longer than policy limit
    kChainImageNotLoaded,   // a chain member could not be parsed
};

struct Finding {
    Severity        severity = Severity::kError;
    Code            code     = Code::kOk;
    std::string     codeId;   // stable token, e.g. "VDI_BAT_ALIAS"
    std::string     message;  // human readable, includes concrete values
    std::uint64_t   offset = 0;                 // relevant file offset (if any)
    std::uint32_t   logicalBlock  = UINT32_MAX; // BAT logical index
    std::uint32_t   physicalBlock = UINT32_MAX; // BAT physical value
    std::string     uuid;                       // related UUID string (if any)
};

enum class Verdict {
    kAccept = 0, // no error/warning
    kWarn   = 1, // warnings only (unless strict policy upgrades)
    kReject = 2, // at least one error
};

const char* toString(Severity severity);
const char* toString(Verdict verdict);
const char* codeName(Code code);

// ---------------------------------------------------------------------------
// UUID (16 raw on-disk bytes; identity comparison uses the raw bytes)
// ---------------------------------------------------------------------------

struct Uuid {
    std::array<std::uint8_t, 16> bytes{};

    bool isNull() const;
    std::string toString() const; // canonical 8-4-4-4-12 form
    bool operator==(const Uuid& other) const { return bytes == other.bytes; }
    bool operator!=(const Uuid& other) const { return !(*this == other); }
    bool operator<(const Uuid& other) const { return bytes < other.bytes; }
};

// Build a UUID from a deterministic 64-bit seed (test/fixture convenience).
Uuid makeUuidFromSeed(std::uint64_t seed);

// ---------------------------------------------------------------------------
// Parsed header + report
// ---------------------------------------------------------------------------

struct VdiHeader {
    std::string   fileInfo;          // NUL-terminated szFileInfo prefix
    std::string   comment;
    std::uint32_t signature      = 0;
    std::uint32_t version        = 0;
    std::uint32_t headerSize     = 0;
    std::uint32_t imageType     = 0;
    std::uint32_t imageFlags    = 0;
    std::uint32_t offBlocks     = 0;
    std::uint32_t offData      = 0;
    std::uint32_t cylinders     = 0;
    std::uint32_t heads         = 0;
    std::uint32_t sectorsPerTrack = 0;
    std::uint64_t diskSize      = 0;
    std::uint32_t blockSize     = 0;
    std::uint32_t blocksInHdd   = 0;
    std::uint32_t blocksAllocated = 0;
    Uuid createUuid;
    Uuid modifierUuid;
    Uuid linkUuid;
    Uuid parentUuid;
};

struct VdiImageReport {
    std::string            path;            // source path or synthetic name
    bool                   headerPresent = false; // full 512-byte header available
    std::uint64_t          fileSize = 0;
    VdiHeader              header;
    std::vector<std::uint32_t> bat;         // empty if BAT could not be loaded
    bool                   batLoaded = false;
    std::vector<Finding>   findings;
    Verdict                verdict = Verdict::kReject;

    bool hasCode(Code code) const;
    const Finding* findFirst(Code code) const;
    std::size_t countSeverity(Severity) const;
};

struct Options {
    // Maximum accepted logical block count (BAT entries). Guards against
    // multi-gigabyte BAT allocations driven by a hostile header. 0 = no cap
    // (the loader still catches std::bad_alloc).
    std::uint64_t maxBatEntries = 64ull * 1024ull * 1024ull;

    // Maximum number of images/nodes allowed in one parent/link dependency
    // chain (inclusive). A chain longer than this is rejected.
    std::uint32_t maxChainDepth = 16;

    // When true, any warning upgrades the per-image / overall verdict to
    // kReject (repository strict intake policy).
    bool strictWarningsAsErrors = false;

    // Emit the legacy CHS geometry cross-check as a warning.
    bool checkChsGeometry = true;
};

// Validate one image already loaded from a filesystem path.
VdiImageReport auditFile(const std::string& path, const Options& options = {});

// Validate one image from an in-memory byte buffer (service may stream a
// fetched artifact into memory for small images / tests).
VdiImageReport auditBytes(const std::vector<std::uint8_t>& data,
                          const std::string& sourceName,
                          const Options& options = {});

// ---------------------------------------------------------------------------
// Multi-file differencing chain joint validation
// ---------------------------------------------------------------------------

struct ChainReport {
    std::vector<Finding> findings;
    Verdict              verdict = Verdict::kAccept;
    std::uint32_t        maxDepth = 0;   // longest dependency chain in nodes
    std::uint32_t        nodeCount = 0;
    std::vector<std::string> cycles;     // human readable cycle paths

    bool hasCode(Code code) const;
    std::size_t countSeverity(Severity) const;
};

// Build the uuidParent/uuidLink dependency graph over the given reports and
// run cycle / depth / dangling-reference checks. Reports themselves are not
// modified; chain findings are returned separately.
ChainReport auditChain(const std::vector<VdiImageReport>& images,
                       const Options& options = {});

struct AuditResult {
    std::vector<VdiImageReport> images;
    ChainReport                chain;
    Verdict                    verdict = Verdict::kAccept; // worst case
};

// Convenience: audit every path as a single chain set and combine verdicts.
AuditResult auditPaths(const std::vector<std::string>& paths,
                       const Options& options = {});

// Apply strict-warning policy to a verdict.
Verdict effectiveVerdict(const VdiImageReport& report, const Options& options);
Verdict effectiveVerdict(const ChainReport& chain, const Options& options);
Verdict combineVerdicts(Verdict a, Verdict b);

// Render a report family as stable plain text (used by the CLI / logs).
std::string formatReportText(const VdiImageReport& report);
std::string formatChainText(const ChainReport& chain);

} // namespace vdi_audit

#endif // VDI_AUDIT_VDI_AUDIT_HPP

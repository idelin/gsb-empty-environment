// qcow2_inspector.hpp - Embeddable, zero-dependency QCOW2 v2/v3 security inspector.
//
// The library parses QCOW2 headers, header extensions, L1/L2 mapping tables
// and the refcount table/blocks using only the C++17 standard library, and
// reports structural violations and host-escape / DoS attack indicators.
//
// Public API (also available in the global namespace as the names exported by
// this project): qcow2::Qcow2Inspector, qcow2::Qcow2Policy,
// qcow2::Qcow2Finding, qcow2::Qcow2Report.

#ifndef QCOW2_SECURITY_QCOW2_INSPECTOR_HPP
#define QCOW2_SECURITY_QCOW2_INSPECTOR_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <string>
#include <vector>

namespace qcow2 {

// Severity ordering: a report is accepted by Qcow2Report::accepted() when it
// contains no finding at or above Qcow2Policy::block_severity (default High).
enum class Qcow2Severity : int {
    Info = 0,
    Low = 1,
    Medium = 2,
    High = 3,
    Critical = 4,
};

// Stable machine-readable finding codes. New codes may be appended; existing
// enumerators are never renumbered.
enum class Qcow2FindingCode : uint32_t {
    None = 0,

    // File / header level
    TruncatedImage = 1,
    BadMagic = 2,
    UnsupportedVersion = 3,
    HeaderTruncated = 4,
    InvalidClusterBits = 5,
    InvalidCryptMethod = 6,
    EncryptionPresent = 7,
    InvalidRefcountOrder = 8,
    InvalidHeaderLength = 9,
    UnknownIncompatibleFeature = 10,
    ImageMarkedCorrupt = 11,
    DirtyBitSet = 12,
    ExternalDataFileFeature = 13,
    CompressionFeature = 14,
    ExtendedL2Unsupported = 15,

    // Backing file
    DangerousBackingFile = 20,
    BackingFileOutOfBounds = 21,

    // Header extensions
    HeaderExtensionLengthOverflow = 30,
    HeaderExtensionBoundaryViolation = 31,
    HeaderExtensionMissingEndMarker = 32,
    UnknownHeaderExtension = 33,
    BackingFormatExtension = 34,

    // L1 table
    L1SizeTooSmall = 40,
    L1OffsetUnaligned = 41,
    L1OffsetInHeaderCluster = 42,
    L1TableOutOfBounds = 43,
    L1EntryReservedBits = 44,
    L1EntryUnaligned = 45,
    L1TargetOverlapsMetadata = 46,
    DuplicateL2Table = 47,
    L2TableOutOfBounds = 48,

    // L2 / data clusters
    L2EntryReservedBits = 50,
    L2ClusterUnaligned = 51,
    L2EntryInvalid = 52,
    DataClusterOutOfBounds = 53,
    DataClusterOverlapsMetadata = 54,
    CompressedClusterOutOfBounds = 55,
    CompressedDescriptorReservedBits = 56,

    // Refcount table / blocks / cross audit
    RefcountTableInvalid = 60,
    RefcountTableOutOfBounds = 61,
    RefcountTableEntryOutOfRange = 62,
    RefcountTableEntryUnaligned = 63,
    RefcountBlockOutOfBounds = 64,
    RefcountBlockMissing = 65,
    RefcountSelfReference = 66,
    RefcountBlockOverlapsMetadata = 67,
    RefcountActiveButZero = 68,
    RefcountSharedButOne = 69,
    RefcountMismatch = 70,

    // Infrastructure
    IoError = 90,
    InternalError = 91,
};

const char* Qcow2FindingCodeName(Qcow2FindingCode code);
const char* Qcow2SeverityName(Qcow2Severity severity);

inline std::ostream& operator<<(std::ostream& out, Qcow2Severity severity) {
    return out << Qcow2SeverityName(severity);
}

inline std::ostream& operator<<(std::ostream& out, Qcow2FindingCode code) {
    return out << Qcow2FindingCodeName(code);
}

// Sentinel for findings that are not tied to a physical cluster index.
constexpr uint64_t kQcow2NoCluster = std::numeric_limits<uint64_t>::max();

struct Qcow2Finding {
    Qcow2FindingCode code = Qcow2FindingCode::None;
    Qcow2Severity severity = Qcow2Severity::Info;
    // Human-readable, self-contained description including concrete values.
    std::string message;
    // Physical cluster index involved (kQcow2NoCluster when not applicable).
    uint64_t cluster_index = kQcow2NoCluster;
    // Byte offset in the image related to the finding (0 when not applicable).
    uint64_t file_offset = 0;
    // Expected / computed reference count (for refcount audit findings).
    uint64_t expected = 0;
    // Declared / actual value found on disk (for refcount audit findings).
    uint64_t actual = 0;
};

struct Qcow2HeaderInfo {
    uint32_t version = 0;
    uint32_t cluster_bits = 0;
    uint64_t cluster_size = 0;
    uint64_t virtual_size = 0;
    uint32_t crypt_method = 0;
    uint32_t l1_size = 0;
    uint64_t l1_table_offset = 0;
    uint64_t refcount_table_offset = 0;
    uint32_t refcount_table_clusters = 0;
    uint32_t refcount_order = 4;  // v2 is always 4 (16-bit entries)
    uint64_t header_length = 0;
    uint64_t incompatible_features = 0;
    uint64_t backing_file_offset = 0;
    uint32_t backing_file_size = 0;
    std::string backing_file;  // raw bytes, may contain embedded NUL
};

struct Qcow2HeaderExtensionInfo {
    uint32_t type = 0;
    uint32_t length = 0;
    uint64_t offset = 0;
    bool end_marker = false;
    std::string data_preview;  // escaped printable prefix of extension data
};

struct Qcow2RefcountAuditInfo {
    uint64_t clusters_scanned = 0;
    uint64_t mismatch_count = 0;
    uint64_t active_zero_count = 0;
    uint64_t shared_one_count = 0;
};

struct Qcow2Report {
    // True when the magic/version and basic geometry could be parsed.
    bool parsed = false;
    bool truncated_findings = false;
    Qcow2Severity block_severity = Qcow2Severity::High;
    uint64_t file_size = 0;

    Qcow2HeaderInfo header;
    std::vector<Qcow2HeaderExtensionInfo> extensions;
    bool end_marker_found = false;
    Qcow2RefcountAuditInfo refcount_audit;
    std::vector<Qcow2Finding> findings;

    // Acceptance policy: no finding at or above block_severity.
    bool accepted() const;
    bool blocked() const { return !accepted(); }

    bool has(Qcow2FindingCode code) const;
    size_t count(Qcow2FindingCode code) const;
    const Qcow2Finding* find(Qcow2FindingCode code) const;
    std::vector<const Qcow2Finding*> findAll(Qcow2FindingCode code) const;

    // Process exit code suitable for a CLI: 0 accepted, 1 blocked, 2 unreadable.
    int exitCode() const;
    std::string summarize() const;
};

struct Qcow2Policy {
    // Admission services should never let qemu-img/block drivers open a
    // tenant-supplied backing chain: any non-empty backing_file is blocked.
    // When false, only the dangerous patterns (absolute path, "..", NUL,
    // protocol scheme) trigger DangerousBackingFile.
    bool block_all_backing_files = true;

    // Reject incompatible feature bits outside known_incompatible_features.
    bool check_unknown_features = true;
    // Stable QCOW2 v3 incompatible feature bits 0..4:
    // DIRTY(0), CORRUPT(1), DATA_FILE(2), COMPRESSION(3), EXT_L2(4).
    uint64_t known_incompatible_features = 0x1FULL;

    bool parse_header_extensions = true;
    bool audit_refcounts = true;
    bool check_metadata_overlap = true;

    // Findings at or above this severity make Qcow2Report::accepted() false.
    Qcow2Severity block_severity = Qcow2Severity::High;

    // Hard cap on retained findings (the scan itself stays bounded by file
    // size); extra findings are dropped and truncated_findings is set.
    size_t max_findings = 20000;
};

// Stateless and thread-safe: inspect() only reads the policy and its argument.
class Qcow2Inspector {
public:
    Qcow2Inspector() = default;
    explicit Qcow2Inspector(Qcow2Policy policy) : policy_(std::move(policy)) {}

    Qcow2Report inspect(const uint8_t* data, std::size_t size) const;
    Qcow2Report inspect(const std::vector<uint8_t>& bytes) const {
        return inspect(bytes.data(), bytes.size());
    }
    // Reads the whole file with std::ifstream (binary) and inspects it.
    Qcow2Report inspectFile(const std::string& path) const;

    const Qcow2Policy& policy() const { return policy_; }

    static bool isQcow2(const uint8_t* data, std::size_t size);
    static bool isQcow2(const std::vector<uint8_t>& bytes) {
        return isQcow2(bytes.data(), bytes.size());
    }

private:
    Qcow2Policy policy_;
};

}  // namespace qcow2

// Export the four required type names in the global namespace as well.
using qcow2::Qcow2Finding;
using qcow2::Qcow2FindingCode;
using qcow2::Qcow2Inspector;
using qcow2::Qcow2Policy;
using qcow2::Qcow2Report;
using qcow2::Qcow2Severity;

#endif  // QCOW2_SECURITY_QCOW2_INSPECTOR_HPP

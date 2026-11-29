#ifndef PERF_DATA_AUDIT_H
#define PERF_DATA_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace perf_audit {

// perf.data (PERFILE2) constants used by the auditor.
inline constexpr std::size_t kPerfFileHeaderSize = 104;
inline constexpr std::size_t kPerfFileSectionSize = 16;
inline constexpr std::size_t kPerfFeatureBitCount = 256;
inline constexpr std::size_t kPerfEventHeaderSize = 8;
inline constexpr uint64_t kMinPerfEventAttrSize = 16;

inline constexpr uint32_t kPerfRecordMmap = 1;
inline constexpr uint32_t kPerfRecordComm = 3;
inline constexpr uint32_t kPerfRecordFork = 7;
inline constexpr uint32_t kPerfRecordMmap2 = 10;

inline constexpr uint32_t kPerfSampleTid = 1U << 1;
inline constexpr uint32_t kPerfSampleTime = 1U << 2;
inline constexpr uint32_t kPerfSampleId = 1U << 6;
inline constexpr uint32_t kPerfSampleStreamId = 1U << 9;
inline constexpr uint32_t kPerfSampleCpu = 1U << 7;
inline constexpr uint32_t kPerfSampleIdentifier = 1U << 16;

inline constexpr uint32_t kProtWrite = 0x2U;
inline constexpr uint32_t kProtExec = 0x4U;

inline constexpr uint64_t kPerfEventAttrSampleTypeOffset = 24;
inline constexpr uint64_t kPerfEventAttrFlagsOffset = 40;
inline constexpr uint64_t kPerfEventAttrSampleIdAllBit = 18;

struct FileSection {
    uint64_t offset = 0;
    uint64_t size = 0;

    bool empty() const noexcept { return size == 0; }
};

struct PerfFileHeader {
    uint64_t attr_size = 0;
    FileSection attrs{};
    FileSection data{};
    FileSection event_types{};
    std::array<uint64_t, 4> adds_features{};

    bool has_feature(std::size_t bit) const noexcept {
        if (bit >= kPerfFeatureBitCount) {
            return false;
        }
        const std::size_t word = bit / 64U;
        const std::size_t shift = bit % 64U;
        return ((adds_features[word] >> shift) & 1ULL) != 0;
    }
};

struct FeatureSection {
    uint32_t index = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct AttrRecord {
    uint64_t entry_offset = 0;
    uint32_t type = 0;
    uint32_t attr_size = 0;
    uint64_t sample_type = 0;
    bool sample_id_all = false;
    FileSection ids{};
    std::vector<uint64_t> sample_ids;
};

struct MmapRecord {
    uint32_t pid = 0;
    uint32_t tid = 0;
    uint64_t addr = 0;
    uint64_t len = 0;
    uint64_t pgoff = 0;
    bool has_prot = false;
    uint32_t prot = 0;
    uint32_t flags = 0;
    std::string filename;
    bool anonymous = false;
    bool writable_executable = false;
};

struct CommRecord {
    uint32_t pid = 0;
    uint32_t tid = 0;
    std::string comm;
};

struct ForkRecord {
    uint32_t pid = 0;
    uint32_t ppid = 0;
    uint32_t tid = 0;
    uint32_t ptid = 0;
    uint64_t time = 0;
};

struct EventRecord {
    uint64_t offset = 0;
    uint32_t type = 0;
    uint16_t misc = 0;
    uint16_t size = 0;
    std::optional<MmapRecord> mmap;
    std::optional<CommRecord> comm;
    std::optional<ForkRecord> fork;
    bool has_sample_id = false;
    uint64_t sample_id_time = 0;
};

enum class ErrorCode : uint32_t {
    kOk = 0,
    kNullBuffer,
    kFileTooShort,
    kBadMagic,
    kBadHeaderSize,
    kBadAttrSize,
    kSectionOverflow,
    kSectionOutOfBounds,
    kSectionOverlapsHeader,
    kFeatureTableOutOfBounds,
    kSectionOverlap,
    kBadAttrsLayout,
    kBadAttrEntry,
    kIdsSectionOutOfBounds,
    kIdsSectionMisaligned,
    kDuplicateSampleId,
    kTruncatedEventHeader,
    kInvalidEventSize,
    kUnalignedEventSize,
    kEventOutOfBounds,
    kBadMmapLayout,
    kAddressOverflow,
    kBadCommLayout,
    kBadForkLayout,
    kBadString,
    kSampleIdTruncated,
    kTimestampRegression,
    kWritableExecutableMapping,
    kIdsSectionOverlap,
};

const char* error_code_name(ErrorCode code) noexcept;

enum class Severity : uint32_t {
    kWarning = 0,
    kError = 1,
};

struct AuditIssue {
    Severity severity = Severity::kError;
    ErrorCode code = ErrorCode::kOk;
    uint64_t offset = 0;
    std::string detail;
};

struct AuditReport {
    PerfFileHeader header{};
    std::vector<AttrRecord> attrs;
    std::vector<FeatureSection> features;
    std::vector<EventRecord> events;
    std::vector<AuditIssue> issues;
    ErrorCode status = ErrorCode::kOk;

    bool ok() const noexcept { return status == ErrorCode::kOk; }
    bool has_warning(ErrorCode code) const noexcept;
    const AuditIssue* first_error() const noexcept;
};

// Audits an in-memory perf.data image. The input is never modified and no
// pointer escapes the lifetime of this call. Returns a report whose status is
// the first fatal validation error, if any. Warnings such as W+X anonymous
// mappings do not make ok() false.
AuditReport audit(const uint8_t* data, std::size_t size);

inline AuditReport audit(const std::vector<uint8_t>& data) {
    return audit(data.data(), data.size());
}

}  // namespace perf_audit

#endif  // PERF_DATA_AUDIT_H

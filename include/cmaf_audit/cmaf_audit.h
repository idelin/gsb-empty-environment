#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace cmaf_audit {

enum class AuditErrorCode {
    kNone = 0,
    kBoxSizeTooSmall,
    kInvalidLargeSize,
    kBoxTruncated,
    kBoxExceedsParent,
    kMalformedFragment,
    kMissingMfhd,
    kDuplicateMfhd,
    kSequenceRegression,
    kMissingTfhd,
    kDuplicateTfhd,
    kMissingTrackId,
    kMissingSampleSize,
    kMissingMdat,
    kSampleOffsetOverflow,
    kSampleRangeOutsideMdat,
    kSampleOverlap,
    kDuplicateSenc,
    kMissingSaiz,
    kMissingSaio,
    kUnsupportedIvSize,
    kSencCountMismatch,
    kSencPayloadSizeMismatch,
    kSaizMismatch,
    kSaioMismatch,
    kSubsampleSizeMismatch,
    kCtrCounterOverflow,
    kIvReuse,
    kCtrCounterOverlap
};

const char* auditErrorCodeName(AuditErrorCode code) noexcept;

struct AuditError {
    AuditErrorCode code = AuditErrorCode::kNone;
    std::string message;
    uint64_t offset = 0;
    bool has_offset = false;
};

struct SubsampleRange {
    uint16_t clear_bytes = 0;
    uint32_t protected_bytes = 0;
};

struct SampleAudit {
    uint64_t file_offset = 0;
    uint32_t size = 0;
    uint32_t trun_index = 0;
    uint32_t index_in_trun = 0;
    std::vector<uint8_t> iv;
    bool has_subsamples = false;
    std::vector<SubsampleRange> subsamples;
};

struct TrafAudit {
    uint32_t track_id = 0;
    std::array<uint8_t, 16> kid{};
    bool has_kid = false;
    bool encrypted = false;
    std::string scheme;
    std::vector<SampleAudit> samples;
};

struct FragmentAudit {
    uint32_t sequence_number = 0;
    uint64_t moof_offset = 0;
    uint64_t mdat_payload_begin = 0;
    uint64_t mdat_payload_end = 0;
    std::vector<TrafAudit> trafs;
};

struct AuditResult {
    bool ok() const noexcept { return errors.empty(); }
    std::vector<AuditError> errors;
    std::vector<FragmentAudit> fragments;
};

class Auditor {
public:
    Auditor();
    ~Auditor();

    Auditor(const Auditor&) = delete;
    Auditor& operator=(const Auditor&) = delete;

    const AuditResult& feed(const uint8_t* data, std::size_t size);
    const AuditResult& result() const noexcept;
    void reset() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

AuditResult auditBuffer(const uint8_t* data, std::size_t size);

}  // namespace cmaf_audit

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace sgx_verify {

inline constexpr uint64_t kPageSize = 4096ULL;
inline constexpr uint8_t kPermNone = 0U;
inline constexpr uint8_t kPermRead = 0x01U;
inline constexpr uint8_t kPermWrite = 0x02U;
inline constexpr uint8_t kPermExecute = 0x04U;
inline constexpr uint8_t kPermAll = kPermRead | kPermWrite | kPermExecute;

enum class PageType : uint8_t {
    Invalid = 0,
    Secs = 1,
    Tcs = 2,
    Reg = 3,
    Va = 4,
    Trim = 5,
};

enum class DebugPolicy : uint8_t {
    Deny,
    Allow,
    Require,
};

enum class IssueCode : int {
    Ok = 0,
    EnclaveSizeZero,
    EnclaveSizeNotPowerOfTwo,
    EnclaveSizeTooSmall,
    BaseAddressAlignment,
    ElRangeExceeded,
    ReservedFieldNonZero,
    DebugPolicyViolation,
    Mode64PolicyViolation,
    SsaFrameSizeInvalid,
    OffsetOutOfRange,
    OffsetNotPageAligned,
    SsaRangeOverflow,
    TcsStateInvalid,
    LayoutOverlap,
    StructuralCodeOverlap,
    EntryPageMissing,
    EntryNotExecutable,
    SegmentBasePageMissing,
    EpcmPhysicalAlignment,
    EpcmAddressAlignment,
    UnknownPageType,
    InvalidPermissionBits,
    TypePermissionViolation,
    WxConflict,
    PendingExecutable,
    CrossEnclavePageAlias,
    DuplicateEpcmRecord,
    UnknownEnclaveOwner,
    DuplicateSecsOwner,
    SecsPageMissing,
    TcsPageMissing,
    EnclaveAddressOutOfRange,
    EnclaveAddressAlias,
    PendingAcceptRequired,
    PermissionMaskInvalid,
    PermissionRelaxationRejected,
    SequenceOrderViolation,
    EtrackRequired,
    EtrackIncomplete,
    OldEpochThreadsActive,
    AcceptRequiredBeforeReclaim,
    PageNotBlocked,
    PageStateInvalid,
    OperationConflict,
};

inline const char* issue_code_name(IssueCode code);

struct Issue {
    IssueCode code = IssueCode::Ok;
    std::string message;
    uint64_t address = 0;
    std::string context;
    bool error = true;
};

class Report {
public:
    void add(IssueCode code,
             std::string message,
             uint64_t address = 0,
             std::string context = {},
             bool error = true) {
        issues_.push_back(Issue{code, std::move(message), address, std::move(context), error});
    }

    void merge(const Report& other) {
        issues_.insert(issues_.end(), other.issues_.begin(), other.issues_.end());
    }

    bool ok() const {
        return std::all_of(issues_.begin(), issues_.end(),
                           [](const Issue& issue) { return !issue.error; });
    }

    std::size_t error_count() const {
        return static_cast<std::size_t>(
            std::count_if(issues_.begin(), issues_.end(),
                          [](const Issue& issue) { return issue.error; }));
    }

    bool has_code(IssueCode code) const {
        return std::any_of(issues_.begin(), issues_.end(),
                           [code](const Issue& issue) { return issue.code == code; });
    }

    const std::vector<Issue>& issues() const { return issues_; }

    std::string to_string() const {
        std::ostringstream output;
        for (const Issue& issue : issues_) {
            output << (issue.error ? "ERROR" : "WARN") << " ["
                   << issue_code_name(issue.code) << ']';
            if (issue.address != 0) {
                output << " @0x" << std::hex << issue.address << std::dec;
            }
            if (!issue.context.empty()) {
                output << ' ' << issue.context;
            }
            output << ": " << issue.message << '\n';
        }
        return output.str();
    }

private:
    std::vector<Issue> issues_;
};

inline const char* issue_code_name(IssueCode code) {
    switch (code) {
        case IssueCode::Ok: return "Ok";
        case IssueCode::EnclaveSizeZero: return "EnclaveSizeZero";
        case IssueCode::EnclaveSizeNotPowerOfTwo: return "EnclaveSizeNotPowerOfTwo";
        case IssueCode::EnclaveSizeTooSmall: return "EnclaveSizeTooSmall";
        case IssueCode::BaseAddressAlignment: return "BaseAddressAlignment";
        case IssueCode::ElRangeExceeded: return "ElRangeExceeded";
        case IssueCode::ReservedFieldNonZero: return "ReservedFieldNonZero";
        case IssueCode::DebugPolicyViolation: return "DebugPolicyViolation";
        case IssueCode::Mode64PolicyViolation: return "Mode64PolicyViolation";
        case IssueCode::SsaFrameSizeInvalid: return "SsaFrameSizeInvalid";
        case IssueCode::OffsetOutOfRange: return "OffsetOutOfRange";
        case IssueCode::OffsetNotPageAligned: return "OffsetNotPageAligned";
        case IssueCode::SsaRangeOverflow: return "SsaRangeOverflow";
        case IssueCode::TcsStateInvalid: return "TcsStateInvalid";
        case IssueCode::LayoutOverlap: return "LayoutOverlap";
        case IssueCode::StructuralCodeOverlap: return "StructuralCodeOverlap";
        case IssueCode::EntryPageMissing: return "EntryPageMissing";
        case IssueCode::EntryNotExecutable: return "EntryNotExecutable";
        case IssueCode::SegmentBasePageMissing: return "SegmentBasePageMissing";
        case IssueCode::EpcmPhysicalAlignment: return "EpcmPhysicalAlignment";
        case IssueCode::EpcmAddressAlignment: return "EpcmAddressAlignment";
        case IssueCode::UnknownPageType: return "UnknownPageType";
        case IssueCode::InvalidPermissionBits: return "InvalidPermissionBits";
        case IssueCode::TypePermissionViolation: return "TypePermissionViolation";
        case IssueCode::WxConflict: return "WxConflict";
        case IssueCode::PendingExecutable: return "PendingExecutable";
        case IssueCode::CrossEnclavePageAlias: return "CrossEnclavePageAlias";
        case IssueCode::DuplicateEpcmRecord: return "DuplicateEpcmRecord";
        case IssueCode::UnknownEnclaveOwner: return "UnknownEnclaveOwner";
        case IssueCode::DuplicateSecsOwner: return "DuplicateSecsOwner";
        case IssueCode::SecsPageMissing: return "SecsPageMissing";
        case IssueCode::TcsPageMissing: return "TcsPageMissing";
        case IssueCode::EnclaveAddressOutOfRange: return "EnclaveAddressOutOfRange";
        case IssueCode::EnclaveAddressAlias: return "EnclaveAddressAlias";
        case IssueCode::PendingAcceptRequired: return "PendingAcceptRequired";
        case IssueCode::PermissionMaskInvalid: return "PermissionMaskInvalid";
        case IssueCode::PermissionRelaxationRejected: return "PermissionRelaxationRejected";
        case IssueCode::SequenceOrderViolation: return "SequenceOrderViolation";
        case IssueCode::EtrackRequired: return "EtrackRequired";
        case IssueCode::EtrackIncomplete: return "EtrackIncomplete";
        case IssueCode::OldEpochThreadsActive: return "OldEpochThreadsActive";
        case IssueCode::AcceptRequiredBeforeReclaim: return "AcceptRequiredBeforeReclaim";
        case IssueCode::PageNotBlocked: return "PageNotBlocked";
        case IssueCode::PageStateInvalid: return "PageStateInvalid";
        case IssueCode::OperationConflict: return "OperationConflict";
    }
    return "UnknownIssueCode";
}

namespace detail {

inline bool checked_add(uint64_t left, uint64_t right, uint64_t& result) {
    result = left + right;
    return result >= left;
}

inline bool checked_mul(uint64_t left, uint64_t right, uint64_t& result) {
    if (right != 0 && left > std::numeric_limits<uint64_t>::max() / right) {
        return false;
    }
    result = left * right;
    return true;
}

template <std::size_t Size>
inline bool all_bytes_zero(const std::array<uint8_t, Size>& bytes) {
    return std::all_of(bytes.begin(), bytes.end(),
                       [](uint8_t byte) { return byte == 0; });
}

} // namespace detail

struct ElRange {
    uint64_t base = 0;
    uint64_t size = 1ULL << 40;

    bool contains(uint64_t address, uint64_t length) const {
        uint64_t range_end = 0;
        uint64_t region_end = 0;
        if (!detail::checked_add(base, size, range_end)) {
            return false;
        }
        if (!detail::checked_add(address, length, region_end)) {
            return false;
        }
        return address >= base && region_end <= range_end;
    }
};

struct Policy {
    ElRange elrange{};
    DebugPolicy debug = DebugPolicy::Deny;
    bool require_mode64 = true;
    bool check_alignment = true;
    bool enforce_wx = true;
    bool enforce_type_permissions = true;
};

struct Attributes {
    static constexpr uint64_t kFlagInitialized = 1ULL << 0;
    static constexpr uint64_t kFlagDebug = 1ULL << 1;
    static constexpr uint64_t kFlagMode64Bit = 1ULL << 2;
    static constexpr uint64_t kFlagProvisionKey = 1ULL << 4;
    static constexpr uint64_t kFlagEinitTokenKey = 1ULL << 5;
    static constexpr uint64_t kFlagKss = 1ULL << 7;

    uint64_t flags = kFlagMode64Bit;
    uint64_t xfrm = 0x0000000000000003ULL;

    constexpr bool is_debug() const { return (flags & kFlagDebug) != 0; }
    constexpr bool is_mode64() const { return (flags & kFlagMode64Bit) != 0; }
};

struct Secs {
    uint64_t size = 0;
    uint64_t baseaddr = 0;
    uint32_t ssa_frame_size_pages = 1;
    uint32_t miscselect = 0;
    std::array<uint8_t, 24> reserved_before_attributes{};
    Attributes attributes{};
    std::array<uint8_t, 32> mrenclave{};
    std::array<uint8_t, 32> mrsigner{};
    std::array<uint8_t, 64> configid{};
    std::array<uint8_t, 16> swdefined{};
    std::array<uint8_t, 3888> reserved_tail{};
};

static_assert(sizeof(Secs) == kPageSize, "SECS image must occupy one 4 KiB EPC page");

struct TcsDescriptor {
    uint64_t tcs_offset = 0;
    uint64_t ossa_offset = 0;
    uint32_t nssa = 1;
    uint32_t cssa = 0;
    uint64_t oentry_offset = 0;
    uint64_t aep_offset = 0;
    uint64_t ofsbase_offset = 0;
    uint64_t ogsbase_offset = 0;
    uint32_t fs_limit = 0x000FFFFFU;
    uint32_t gs_limit = 0x000FFFFFU;
};

struct Interval {
    uint64_t begin = 0;
    uint64_t end = 0;
};

inline bool intervals_overlap(const Interval& left, const Interval& right) {
    return left.begin < right.end && right.begin < left.end;
}

inline bool interval_contains(const Interval& interval, uint64_t address) {
    return address >= interval.begin && address < interval.end;
}

struct VirtualPage {
    uint64_t offset = 0;
    uint64_t size = kPageSize;
    PageType type = PageType::Reg;
    uint8_t permissions = kPermRead | kPermWrite;
    std::string label;
};

struct EpcmEntry {
    bool valid = false;
    uint8_t permissions = kPermRead;
    PageType type = PageType::Invalid;
    uint64_t enclave_secs = 0;
    uint64_t enclave_address = 0;
    bool pending = false;
    bool modified = false;
    bool blocked = false;
    bool restriction_in_progress = false;
};

struct EpcmRecord {
    uint64_t epc_physical = 0;
    EpcmEntry entry{};
};

struct EnclaveInstance {
    uint64_t secs_epc_physical = 0;
    Secs secs;
    std::vector<TcsDescriptor> tcs;
};

struct SgxSnapshot {
    Policy policy{};
    std::vector<EnclaveInstance> enclaves;
    std::vector<EpcmRecord> epcm;
};

inline void validate_permission_mask(uint8_t permissions,
                                     PageType type,
                                     const Policy& policy,
                                     Report& report,
                                     uint64_t address = 0) {
    if ((permissions & 0xF8U) != 0U) {
        report.add(IssueCode::InvalidPermissionBits,
                   "EPCM permissions contain reserved RWX bits",
                   address);
    }
    if (policy.enforce_wx && type == PageType::Reg &&
        (permissions & kPermWrite) != 0 && (permissions & kPermExecute) != 0) {
        report.add(IssueCode::WxConflict,
                   "PT_REG page simultaneously has W and X",
                   address);
    }
    if (policy.enforce_type_permissions &&
        (type == PageType::Secs || type == PageType::Tcs || type == PageType::Va) &&
        permissions != kPermNone) {
        report.add(IssueCode::TypePermissionViolation,
                   "hardware metadata page type must have R/W/X disabled",
                   address);
    }
}

inline const VirtualPage* find_virtual_page(const std::vector<VirtualPage>& pages,
                                           uint64_t offset) {
    for (const VirtualPage& page : pages) {
        uint64_t end = 0;
        if (detail::checked_add(page.offset, page.size, end) &&
            offset >= page.offset && offset < end) {
            return &page;
        }
    }
    return nullptr;
}

inline Report audit_permission_transition(const EpcmEntry& before,
                                          uint8_t next_permissions,
                                          bool eaccept_completed,
                                          const Policy& policy = Policy{}) {
    Report report;
    validate_permission_mask(next_permissions, before.type, policy, report,
                              before.enclave_address);
    if (before.valid && before.pending && !eaccept_completed) {
        report.add(IssueCode::PendingAcceptRequired,
                   "PENDING page permission state changed without EACCEPT",
                   before.enclave_address);
    }
    return report;
}

class SgxVerifier {
public:
    SgxVerifier() = default;
    explicit SgxVerifier(const Policy& policy) : policy_(policy) {}

    const Policy& policy() const { return policy_; }

    Report validate_secs(const Secs& secs) const;
    Report validate_layout(const Secs& secs,
                           const std::vector<TcsDescriptor>& tcs,
                           const std::vector<VirtualPage>* pages = nullptr) const;
    Report validate_epcm(const std::vector<EpcmRecord>& table) const;
    Report validate_snapshot(const SgxSnapshot& snapshot) const;
    Report verify_snapshot(const SgxSnapshot& snapshot) const {
        return validate_snapshot(snapshot);
    }

private:
    Policy policy_{};
};

inline Report SgxVerifier::validate_secs(const Secs& secs) const {
    Report report;

    if (secs.size == 0) {
        report.add(IssueCode::EnclaveSizeZero, "SECS.SIZE must be nonzero");
    } else {
        if ((secs.size & (secs.size - 1)) != 0) {
            report.add(IssueCode::EnclaveSizeNotPowerOfTwo,
                       "SECS.SIZE must be a power of two", 0, "SIZE=" + std::to_string(secs.size));
        }
        if (secs.size < kPageSize) {
            report.add(IssueCode::EnclaveSizeTooSmall,
                       "SECS.SIZE must contain at least one 4 KiB page", secs.size);
        }
        if (policy_.check_alignment && secs.baseaddr % secs.size != 0) {
            report.add(IssueCode::BaseAddressAlignment,
                       "BASEADDR is not naturally aligned to SIZE",
                       secs.baseaddr, "SIZE=" + std::to_string(secs.size));
        }
        if (!policy_.elrange.contains(secs.baseaddr, secs.size)) {
            report.add(IssueCode::ElRangeExceeded,
                       "enclave BASEADDR/SIZE range is outside ELRANGE",
                       secs.baseaddr);
        }
    }

    if (!detail::all_bytes_zero(secs.reserved_before_attributes)) {
        report.add(IssueCode::ReservedFieldNonZero,
                   "SECS reserved bytes before ATTRIBUTES are nonzero");
    }
    if (!detail::all_bytes_zero(secs.reserved_tail)) {
        report.add(IssueCode::ReservedFieldNonZero,
                   "SECS reserved tail bytes are nonzero");
    }

    if (policy_.require_mode64 && !secs.attributes.is_mode64()) {
        report.add(IssueCode::Mode64PolicyViolation,
                   "ATTRIBUTES.MODE64BIT does not satisfy policy",
                   secs.baseaddr);
    }

    if (policy_.debug == DebugPolicy::Deny && secs.attributes.is_debug()) {
        report.add(IssueCode::DebugPolicyViolation,
                   "DEBUG enclave attribute is forbidden by policy",
                   secs.baseaddr);
    } else if (policy_.debug == DebugPolicy::Require && !secs.attributes.is_debug()) {
        report.add(IssueCode::DebugPolicyViolation,
                   "DEBUG enclave attribute is required by policy",
                   secs.baseaddr);
    }

    if (secs.ssa_frame_size_pages == 0) {
        report.add(IssueCode::SsaFrameSizeInvalid,
                   "SSAFRAMESIZE must be nonzero");
    }

    uint64_t frame_bytes = 0;
    if (!detail::checked_mul(static_cast<uint64_t>(secs.ssa_frame_size_pages),
                             kPageSize, frame_bytes)) {
        report.add(IssueCode::SsaRangeOverflow,
                   "SSAFRAMESIZE page multiplication overflowed");
    } else if (secs.size != 0 && frame_bytes > secs.size) {
        report.add(IssueCode::SsaFrameSizeInvalid,
                   "one SSA frame is larger than SECS.SIZE", frame_bytes);
    }

    return report;
}

inline Report SgxVerifier::validate_layout(
        const Secs& secs,
        const std::vector<TcsDescriptor>& tcs,
        const std::vector<VirtualPage>* pages) const {
    Report report = validate_secs(secs);

    uint64_t frame_bytes = 0;
    detail::checked_mul(static_cast<uint64_t>(secs.ssa_frame_size_pages),
                         kPageSize, frame_bytes);

    struct StructuralRange {
        Interval interval;
        std::string label;
    };
    std::vector<StructuralRange> ranges;
    std::vector<StructuralRange> segment_anchors;

    auto check_offset_range = [&](uint64_t offset, const std::string& field,
                                  std::size_t index) {
        if (offset >= secs.size) {
            report.add(IssueCode::OffsetOutOfRange,
                       field + " is not in [0, SIZE)",
                       offset, "TCS[" + std::to_string(index) + "]");
        }
    };

    auto check_page_alignment = [&](uint64_t offset, const std::string& field,
                                    std::size_t index) {
        if (policy_.check_alignment && offset % kPageSize != 0) {
            report.add(IssueCode::OffsetNotPageAligned,
                       field + " must be page aligned",
                       offset, "TCS[" + std::to_string(index) + "]");
        }
    };

    for (std::size_t index = 0; index < tcs.size(); ++index) {
        const TcsDescriptor& tcs_descriptor = tcs[index];
        const std::string tcs_label = "TCS[" + std::to_string(index) + "]";

        uint64_t tcs_end = 0;
        const bool tcs_end_ok =
                detail::checked_add(tcs_descriptor.tcs_offset, kPageSize, tcs_end);
        check_page_alignment(tcs_descriptor.tcs_offset, "TCS page offset", index);
        if (tcs_descriptor.tcs_offset >= secs.size || !tcs_end_ok ||
            tcs_end > secs.size) {
            report.add(IssueCode::OffsetOutOfRange,
                       "TCS page is not fully contained in [0, SIZE)",
                       tcs_descriptor.tcs_offset, tcs_label);
        }
        ranges.push_back({Interval{tcs_descriptor.tcs_offset,
                                    tcs_end_ok ? tcs_end : tcs_descriptor.tcs_offset},
                           tcs_label});

        check_offset_range(tcs_descriptor.ossa_offset, "OSSA", index);
        check_page_alignment(tcs_descriptor.ossa_offset, "OSSA", index);
        if (tcs_descriptor.nssa == 0) {
            report.add(IssueCode::TcsStateInvalid,
                       "NSSA must be nonzero",
                       tcs_descriptor.ossa_offset, tcs_label);
        }

        uint64_t ssa_span = 0;
        uint64_t ssa_end = 0;
        const bool span_ok = detail::checked_mul(
                static_cast<uint64_t>(tcs_descriptor.nssa), frame_bytes, ssa_span);
        const bool end_ok = span_ok &&
                detail::checked_add(tcs_descriptor.ossa_offset, ssa_span, ssa_end);
        if (!span_ok || !end_ok || ssa_end > secs.size) {
            report.add(IssueCode::SsaRangeOverflow,
                       "SSA array [OSSA, OSSA+NSSA*SSAFRAMESIZE) exceeds enclave",
                       tcs_descriptor.ossa_offset, tcs_label);
        } else {
            ranges.push_back({Interval{tcs_descriptor.ossa_offset, ssa_end},
                              "SSA[" + std::to_string(index) + "]"});
        }

        check_offset_range(tcs_descriptor.oentry_offset, "OENTRY", index);
        check_offset_range(tcs_descriptor.ofsbase_offset, "OFSBASE", index);
        check_offset_range(tcs_descriptor.ogsbase_offset, "OGSBASE", index);
        check_page_alignment(tcs_descriptor.ofsbase_offset, "OFSBASE", index);
        check_page_alignment(tcs_descriptor.ogsbase_offset, "OGSBASE", index);

        if (tcs_descriptor.cssa > tcs_descriptor.nssa) {
            report.add(IssueCode::TcsStateInvalid,
                       "CSSA is larger than NSSA",
                       tcs_descriptor.oentry_offset, tcs_label);
        }

        uint64_t fs_end = 0;
        uint64_t gs_end = 0;
        if (detail::checked_add(tcs_descriptor.ofsbase_offset, kPageSize, fs_end)) {
            segment_anchors.push_back(
                    {Interval{tcs_descriptor.ofsbase_offset, fs_end},
                     "OFSBASE[" + std::to_string(index) + "]"});
        }
        if (detail::checked_add(tcs_descriptor.ogsbase_offset, kPageSize, gs_end)) {
            segment_anchors.push_back(
                    {Interval{tcs_descriptor.ogsbase_offset, gs_end},
                     "OGSBASE[" + std::to_string(index) + "]"});
        }
    }

    for (std::size_t left = 0; left < ranges.size(); ++left) {
        for (std::size_t right = left + 1; right < ranges.size(); ++right) {
            if (intervals_overlap(ranges[left].interval, ranges[right].interval)) {
                report.add(IssueCode::LayoutOverlap,
                           "TCS/SSA layout regions overlap",
                           ranges[left].interval.begin,
                           ranges[left].label + " <-> " + ranges[right].label);
            }
        }
    }

    for (std::size_t left = 0; left < segment_anchors.size(); ++left) {
        for (std::size_t right = left + 1; right < segment_anchors.size(); ++right) {
            if (intervals_overlap(segment_anchors[left].interval,
                                  segment_anchors[right].interval)) {
                report.add(IssueCode::LayoutOverlap,
                           "FS/GS base page regions overlap",
                           segment_anchors[left].interval.begin,
                           segment_anchors[left].label + " <-> " +
                                   segment_anchors[right].label);
            }
        }
    }

    for (const StructuralRange& range : ranges) {
        for (const TcsDescriptor& tcs_descriptor : tcs) {
            if (interval_contains(range.interval, tcs_descriptor.oentry_offset)) {
                report.add(IssueCode::LayoutOverlap,
                           "OENTRY points into a TCS/SSA region",
                           tcs_descriptor.oentry_offset, range.label);
            }
            if (intervals_overlap(range.interval,
                                  Interval{tcs_descriptor.ofsbase_offset,
                                           tcs_descriptor.ofsbase_offset + kPageSize})) {
                report.add(IssueCode::LayoutOverlap,
                           "OFSBASE overlaps a TCS/SSA region",
                           tcs_descriptor.ofsbase_offset, range.label);
            }
            if (intervals_overlap(range.interval,
                                  Interval{tcs_descriptor.ogsbase_offset,
                                           tcs_descriptor.ogsbase_offset + kPageSize})) {
                report.add(IssueCode::LayoutOverlap,
                           "OGSBASE overlaps a TCS/SSA region",
                           tcs_descriptor.ogsbase_offset, range.label);
            }
        }
    }

    if (pages != nullptr) {
        for (const StructuralRange& range : ranges) {
            for (const VirtualPage& page : *pages) {
                uint64_t page_end = 0;
                if (!detail::checked_add(page.offset, page.size, page_end)) {
                    continue;
                }
                const Interval page_interval{page.offset, page_end};
                if (page.type == PageType::Reg &&
                    (page.permissions & kPermExecute) != 0 &&
                    intervals_overlap(range.interval, page_interval)) {
                    report.add(IssueCode::StructuralCodeOverlap,
                               "TCS/SSA region covers an executable code page",
                               range.interval.begin,
                               range.label + " <-> " + page.label);
                }
            }
        }

        for (const TcsDescriptor& tcs_descriptor : tcs) {
            if (tcs_descriptor.oentry_offset < secs.size) {
                const VirtualPage* entry_page =
                        find_virtual_page(*pages, tcs_descriptor.oentry_offset);
                if (entry_page == nullptr) {
                    report.add(IssueCode::EntryPageMissing,
                               "OENTRY is not backed by an EPCM page",
                               tcs_descriptor.oentry_offset);
                } else if (entry_page->type != PageType::Reg ||
                           (entry_page->permissions & kPermExecute) == 0) {
                    report.add(IssueCode::EntryNotExecutable,
                               "OENTRY does not point to an executable PT_REG page",
                               tcs_descriptor.oentry_offset, entry_page->label);
                }
            }

            const VirtualPage* fs_page =
                    find_virtual_page(*pages, tcs_descriptor.ofsbase_offset);
            if (fs_page == nullptr && tcs_descriptor.ofsbase_offset < secs.size) {
                report.add(IssueCode::SegmentBasePageMissing,
                           "OFSBASE is not backed by an EPCM page",
                           tcs_descriptor.ofsbase_offset);
            }
            const VirtualPage* gs_page =
                    find_virtual_page(*pages, tcs_descriptor.ogsbase_offset);
            if (gs_page == nullptr && tcs_descriptor.ogsbase_offset < secs.size) {
                report.add(IssueCode::SegmentBasePageMissing,
                           "OGSBASE is not backed by an EPCM page",
                           tcs_descriptor.ogsbase_offset);
            }
        }
    }

    return report;
}

inline Report SgxVerifier::validate_epcm(const std::vector<EpcmRecord>& table) const {
    Report report;
    std::map<uint64_t, std::size_t> first_record_by_physical;

    for (std::size_t index = 0; index < table.size(); ++index) {
        const EpcmRecord& record = table[index];
        const EpcmEntry& entry = record.entry;

        auto first_it = first_record_by_physical.find(record.epc_physical);
        if (first_it != first_record_by_physical.end()) {
            const EpcmEntry& first = table[first_it->second].entry;
            if (first.enclave_secs != entry.enclave_secs) {
                report.add(IssueCode::CrossEnclavePageAlias,
                           "same EPC physical page is assigned to two enclaves",
                           record.epc_physical,
                           "owner 0x" + std::to_string(first.enclave_secs) +
                                   " <-> owner 0x" + std::to_string(entry.enclave_secs));
            } else {
                report.add(IssueCode::DuplicateEpcmRecord,
                           "duplicate EPCM record for one physical page",
                           record.epc_physical);
            }
        } else {
            first_record_by_physical.emplace(record.epc_physical, index);
        }

        if (record.epc_physical == 0 || record.epc_physical % kPageSize != 0) {
            report.add(IssueCode::EpcmPhysicalAlignment,
                       "EPC physical address must be nonzero and page aligned",
                       record.epc_physical);
        }

        if (!entry.valid) {
            if (entry.pending || entry.modified || entry.blocked ||
                entry.restriction_in_progress || entry.type != PageType::Invalid ||
                entry.permissions != kPermNone || entry.enclave_secs != 0 ||
                entry.enclave_address != 0) {
                report.add(IssueCode::PageStateInvalid,
                           "invalid EPCM record still contains active page state",
                           record.epc_physical);
            }
            continue;
        }

        if (entry.enclave_secs == 0 || entry.enclave_secs % kPageSize != 0) {
            report.add(IssueCode::EpcmPhysicalAlignment,
                       "ENCLAVESECS must reference a page-aligned SECS EPC page",
                       entry.enclave_secs);
        }
        if (entry.enclave_address == 0 || entry.enclave_address % kPageSize != 0) {
            report.add(IssueCode::EpcmAddressAlignment,
                       "ENCLAVEADDRESS must be nonzero and page aligned",
                       entry.enclave_address);
        }

        if (entry.type == PageType::Invalid) {
            report.add(IssueCode::UnknownPageType,
                       "VALID EPCM entry has PT_INVALID page type",
                       record.epc_physical);
        }

        validate_permission_mask(entry.permissions, entry.type, policy_, report,
                                 record.epc_physical);

        if (entry.pending && entry.type != PageType::Reg) {
            report.add(IssueCode::PageStateInvalid,
                       "PENDING EPCM page must be PT_REG for EAUG/EACCEPT",
                       record.epc_physical);
        }
        if (entry.restriction_in_progress && entry.type != PageType::Reg) {
            report.add(IssueCode::PageStateInvalid,
                       "PR permission-restriction state requires PT_REG",
                       record.epc_physical);
        }

        if (entry.pending && (entry.permissions & kPermExecute) != 0) {
            report.add(IssueCode::PendingExecutable,
                       "PENDING page carries execute permission before EACCEPT",
                       entry.enclave_address);
        }
    }

    return report;
}

inline Report SgxVerifier::validate_snapshot(const SgxSnapshot& snapshot) const {
    Report report = validate_epcm(snapshot.epcm);
    std::map<uint64_t, const EnclaveInstance*> owners;

    for (const EnclaveInstance& enclave : snapshot.enclaves) {
        if (enclave.secs_epc_physical == 0 ||
            enclave.secs_epc_physical % kPageSize != 0) {
            report.add(IssueCode::EpcmPhysicalAlignment,
                       "enclave SECS EPC address is invalid",
                       enclave.secs_epc_physical);
        }

        auto owner_inserted = owners.emplace(enclave.secs_epc_physical, &enclave);
        if (!owner_inserted.second) {
            report.add(IssueCode::DuplicateSecsOwner,
                       "two enclave instances share one SECS EPC page",
                       enclave.secs_epc_physical);
        }

        std::vector<VirtualPage> pages;
        std::map<uint64_t, uint64_t> address_to_physical;

        for (const EpcmRecord& record : snapshot.epcm) {
            const EpcmEntry& entry = record.entry;
            if (!entry.valid || entry.enclave_secs != enclave.secs_epc_physical) {
                continue;
            }

            uint64_t offset = 0;
            if (entry.enclave_address < enclave.secs.baseaddr) {
                report.add(IssueCode::EnclaveAddressOutOfRange,
                           "ENCLAVEADDRESS is below SECS.BASEADDR",
                           entry.enclave_address);
            } else {
                offset = entry.enclave_address - enclave.secs.baseaddr;
                if (offset >= enclave.secs.size) {
                    report.add(IssueCode::EnclaveAddressOutOfRange,
                               "ENCLAVEADDRESS is above SECS.SIZE",
                               entry.enclave_address);
                }
            }
            if (offset % kPageSize != 0) {
                report.add(IssueCode::EpcmAddressAlignment,
                           "ENCLAVEADDRESS offset is not page aligned",
                           entry.enclave_address);
            }

            pages.push_back(VirtualPage{
                    offset, kPageSize, entry.type, entry.permissions,
                    "EPCM physical 0x" + std::to_string(record.epc_physical)});

            if (offset < enclave.secs.size) {
                auto address_it = address_to_physical.emplace(offset, record.epc_physical);
                if (!address_it.second && address_it.first->second != record.epc_physical) {
                    report.add(IssueCode::EnclaveAddressAlias,
                               "two valid EPC pages use the same enclave address",
                               entry.enclave_address);
                }
            }
        }

        report.merge(validate_layout(enclave.secs, enclave.tcs, &pages));

        bool secs_record_found = false;
        for (const EpcmRecord& record : snapshot.epcm) {
            if (record.epc_physical != enclave.secs_epc_physical) {
                continue;
            }
            secs_record_found = true;
            if (!record.entry.valid || record.entry.type != PageType::Secs ||
                record.entry.enclave_secs != enclave.secs_epc_physical) {
                report.add(IssueCode::SecsPageMissing,
                           "EPCM SECS record is missing or has inconsistent ownership",
                           enclave.secs_epc_physical);
            }
        }
        if (!secs_record_found) {
            report.add(IssueCode::SecsPageMissing,
                       "no EPCM record describes the enclave SECS page",
                       enclave.secs_epc_physical);
        }

        for (const TcsDescriptor& tcs_descriptor : enclave.tcs) {
            bool tcs_record_found = false;
            for (const EpcmRecord& record : snapshot.epcm) {
                const EpcmEntry& entry = record.entry;
                if (!entry.valid || entry.type != PageType::Tcs ||
                    entry.enclave_secs != enclave.secs_epc_physical) {
                    continue;
                }
                if (entry.enclave_address >= enclave.secs.baseaddr &&
                    entry.enclave_address - enclave.secs.baseaddr ==
                            tcs_descriptor.tcs_offset) {
                    tcs_record_found = true;
                    break;
                }
            }
            if (!tcs_record_found) {
                report.add(IssueCode::TcsPageMissing,
                           "TCS descriptor has no matching PT_TCS EPCM record",
                           tcs_descriptor.tcs_offset);
            }
        }
    }

    for (const EpcmRecord& record : snapshot.epcm) {
        if (record.entry.valid &&
            owners.find(record.entry.enclave_secs) == owners.end()) {
            report.add(IssueCode::UnknownEnclaveOwner,
                       "EPCM entry references an unregistered ENCLAVESECS",
                       record.entry.enclave_secs,
                       "EPC physical 0x" + std::to_string(record.epc_physical));
        }
    }

    return report;
}

enum class ReclamationKind : uint8_t {
    ERemove,
    EWriteBack,
};

struct ReclamationGate {
    bool etrack_issued = false;
    bool etrack_completed = false;
    uint64_t epoch = 0;
    std::size_t active_threads_at_track = 0;
    std::size_t remaining_old_epoch_threads = 0;
    bool old_epoch_quiesced = false;
    bool page_blocked = false;
    bool trim_page = false;
    bool trim_accepted = false;
};

inline Report audit_reclamation_gate(const ReclamationGate& gate,
                                     ReclamationKind kind) {
    Report report;
    if (!gate.etrack_issued) {
        report.add(IssueCode::EtrackRequired,
                   "EREMOVE/EWB reclamation requires ETRACK before page recycle");
    } else if (!gate.etrack_completed) {
        report.add(IssueCode::EtrackIncomplete,
                   "ETRACK tracking setup has not completed");
    }

    if (gate.remaining_old_epoch_threads != 0 || !gate.old_epoch_quiesced) {
        report.add(IssueCode::OldEpochThreadsActive,
                   "all threads active at ETRACK must exit the old epoch",
                   gate.epoch);
    }

    if (kind == ReclamationKind::EWriteBack && !gate.page_blocked) {
        report.add(IssueCode::PageNotBlocked,
                   "EWB requires an EBLOCKed page");
    }

    if (gate.trim_page && !gate.trim_accepted) {
        report.add(IssueCode::AcceptRequiredBeforeReclaim,
                   "PT_TRIM change must be accepted by EACCEPT before EREMOVE");
    }

    return report;
}

enum class WorkflowState : uint8_t {
    Empty,
    Active,
    PendingAdd,
    PermissionRestricting,
    TrimPrepared,
    Blocked,
    TrackAwaitingExit,
    TrackQuiesced,
    Removed,
    WrittenBack,
};

struct TrackSession {
    uint64_t epoch = 0;
    uint64_t secs_physical = 0;
    std::set<uint64_t> active_threads;
    std::set<uint64_t> exited_threads;
    bool quiesced = false;
};

struct PageWorkflow {
    uint64_t physical = 0;
    EpcmEntry epcm{};
    WorkflowState state = WorkflowState::Empty;
    uint64_t track_epoch = 0;
    bool etrack_issued = false;
    bool trim_accepted = false;
    std::set<uint64_t> remaining_threads;
    uint64_t modpr_sequence = 0;
    uint64_t modt_sequence = 0;
    uint64_t block_sequence = 0;
    uint64_t track_sequence = 0;
};

class Sgx2Auditor {
public:
    explicit Sgx2Auditor(Policy policy = Policy{}) : policy_(policy) {}

    Report register_secs(uint64_t secs_physical, const Secs& secs) {
        if (secs_physical == 0 || secs_physical % kPageSize != 0) {
            return failure(IssueCode::EpcmPhysicalAlignment,
                           "SECS EPC physical address is invalid", secs_physical);
        }
        Report validation = SgxVerifier(policy_).validate_secs(secs);
        if (!validation.ok()) {
            return validation;
        }
        if (secs_.find(secs_physical) != secs_.end()) {
            return failure(IssueCode::OperationConflict,
                           "SECS is already registered", secs_physical);
        }

        secs_.emplace(secs_physical, secs);
        PageWorkflow workflow;
        workflow.physical = secs_physical;
        workflow.state = WorkflowState::Active;
        workflow.epcm.valid = true;
        workflow.epcm.type = PageType::Secs;
        workflow.epcm.permissions = kPermNone;
        workflow.epcm.enclave_secs = secs_physical;
        workflow.epcm.enclave_address = secs.baseaddr;
        pages_[secs_physical] = workflow;
        return Report{};
    }

    Report load_snapshot(const SgxSnapshot& snapshot) {
        Report validation = SgxVerifier(policy_).validate_snapshot(snapshot);
        if (!validation.ok()) {
            return validation;
        }

        pages_.clear();
        secs_.clear();
        sessions_.clear();
        next_epoch_ = 1;
        event_sequence_ = 0;

        for (const EnclaveInstance& enclave : snapshot.enclaves) {
            secs_.emplace(enclave.secs_epc_physical, enclave.secs);
        }
        for (const EpcmRecord& record : snapshot.epcm) {
            PageWorkflow workflow;
            workflow.physical = record.epc_physical;
            workflow.epcm = record.entry;
            if (!record.entry.valid) {
                workflow.state = WorkflowState::Empty;
            } else if (record.entry.pending) {
                workflow.state = WorkflowState::PendingAdd;
            } else if (record.entry.type == PageType::Trim) {
                workflow.state = WorkflowState::TrimPrepared;
            } else if (record.entry.blocked) {
                workflow.state = WorkflowState::Blocked;
            } else {
                workflow.state = WorkflowState::Active;
            }
            if (record.entry.type == PageType::Trim) {
                workflow.modt_sequence = next_event_sequence();
            }
            if (record.entry.blocked) {
                workflow.block_sequence = next_event_sequence();
            }
            if (record.entry.restriction_in_progress) {
                workflow.modpr_sequence = next_event_sequence();
            }
            pages_[record.epc_physical] = workflow;
        }
        return Report{};
    }

    Report import_page(const EpcmRecord& record,
                       WorkflowState state = WorkflowState::Active) {
        Report validation =
                SgxVerifier(policy_).validate_epcm(std::vector<EpcmRecord>{record});
        if (!validation.ok()) {
            return validation;
        }

        auto existing = pages_.find(record.epc_physical);
        if (existing != pages_.end() && existing->second.epcm.valid) {
            if (existing->second.epcm.enclave_secs != record.entry.enclave_secs) {
                return failure(IssueCode::CrossEnclavePageAlias,
                               "imported EPC page belongs to another enclave",
                               record.epc_physical);
            }
            return failure(IssueCode::OperationConflict,
                           "EPC page is already imported", record.epc_physical);
        }

        PageWorkflow workflow;
        workflow.physical = record.epc_physical;
        workflow.epcm = record.entry;
        workflow.state = state;
        if (record.entry.blocked) {
            workflow.block_sequence = next_event_sequence();
        }
        if (record.entry.type == PageType::Trim) {
            workflow.modt_sequence = next_event_sequence();
        }
        pages_[record.epc_physical] = workflow;
        return Report{};
    }

    Report eaug(uint64_t physical,
                uint64_t owner_secs,
                uint64_t enclave_address,
                uint8_t requested_permissions) {
        if (physical == 0 || physical % kPageSize != 0) {
            return failure(IssueCode::EpcmPhysicalAlignment,
                           "EAUG EPC physical address is invalid", physical);
        }
        if (secs_.find(owner_secs) == secs_.end()) {
            return failure(IssueCode::UnknownEnclaveOwner,
                           "EAUG owner SECS is not registered", owner_secs);
        }

        Report permission_report;
        validate_permission_mask(requested_permissions, PageType::Reg, policy_,
                                 permission_report, enclave_address);
        if (!permission_report.ok()) {
            return permission_report;
        }

        auto existing = pages_.find(physical);
        if (existing != pages_.end() && existing->second.epcm.valid) {
            if (existing->second.epcm.enclave_secs != owner_secs) {
                return failure(IssueCode::CrossEnclavePageAlias,
                               "EAUG targets an EPC page already owned by another enclave",
                               physical);
            }
            return failure(IssueCode::OperationConflict,
                           "EPC page is already allocated", physical);
        }

        PageWorkflow workflow;
        workflow.physical = physical;
        workflow.state = WorkflowState::PendingAdd;
        workflow.epcm.valid = true;
        workflow.epcm.permissions = requested_permissions;
        workflow.epcm.type = PageType::Reg;
        workflow.epcm.enclave_secs = owner_secs;
        workflow.epcm.enclave_address = enclave_address;
        workflow.epcm.pending = true;
        pages_[physical] = workflow;
        return Report{};
    }

    Report eaccept(uint64_t physical, uint8_t accepted_permissions) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EACCEPT target is not a valid EPC page", physical);
        }
        if (!workflow->epcm.pending) {
            return failure(IssueCode::SequenceOrderViolation,
                           "EACCEPT requires a PENDING EAUG page", physical);
        }

        Report transition = audit_permission_transition(
                workflow->epcm, accepted_permissions, true, policy_);
        if (!transition.ok()) {
            return transition;
        }

        workflow->epcm.pending = false;
        workflow->epcm.permissions = accepted_permissions;
        workflow->state = WorkflowState::Active;
        return Report{};
    }

    Report modpr(uint64_t physical, uint8_t new_permissions) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EMODPR target is not a valid EPC page", physical);
        }
        if (workflow->epcm.type != PageType::Reg) {
            return failure(IssueCode::TypePermissionViolation,
                           "EMODPR only applies to PT_REG pages", physical);
        }

        Report permission_report;
        validate_permission_mask(new_permissions, PageType::Reg, policy_,
                                 permission_report, physical);
        if (!permission_report.ok()) {
            return permission_report;
        }

        const uint8_t restrictable_mask =
                static_cast<uint8_t>(kPermAll ^ workflow->epcm.permissions);
        if ((new_permissions & restrictable_mask) != 0) {
            return failure(IssueCode::PermissionRelaxationRejected,
                           "EMODPR may only remove R/W/X bits", physical);
        }

        workflow->epcm.permissions = new_permissions;
        workflow->epcm.restriction_in_progress = true;
        workflow->state = WorkflowState::PermissionRestricting;
        workflow->modpr_sequence = next_event_sequence();
        workflow->track_epoch = 0;
        workflow->etrack_issued = false;
        workflow->track_sequence = 0;
        workflow->trim_accepted = false;
        workflow->remaining_threads.clear();
        return Report{};
    }

    Report accept_permission_restriction(uint64_t physical) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EACCEPT target is not a valid EPC page", physical);
        }
        if (!workflow->epcm.restriction_in_progress) {
            return failure(IssueCode::SequenceOrderViolation,
                           "no EMODPR restriction is awaiting EACCEPT", physical);
        }
        const TrackSession* session = find_session(workflow->track_epoch);
        if (!workflow->etrack_issued || session == nullptr || !session->quiesced) {
            return failure(IssueCode::OldEpochThreadsActive,
                           "ETRACK shootdown must complete before restriction EACCEPT",
                           physical);
        }

        workflow->epcm.restriction_in_progress = false;
        workflow->state = WorkflowState::Active;
        return Report{};
    }

    Report modt_trim(uint64_t physical) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EMODT target is not a valid EPC page", physical);
        }
        if (workflow->epcm.type != PageType::Reg &&
            workflow->epcm.type != PageType::Tcs) {
            return failure(IssueCode::PageStateInvalid,
                           "EMODT to PT_TRIM requires PT_REG or PT_TCS", physical);
        }

        workflow->epcm.type = PageType::Trim;
        workflow->epcm.modified = true;
        workflow->state = WorkflowState::TrimPrepared;
        workflow->modt_sequence = next_event_sequence();
        workflow->track_epoch = 0;
        workflow->etrack_issued = false;
        workflow->track_sequence = 0;
        workflow->trim_accepted = false;
        workflow->remaining_threads.clear();
        return Report{};
    }

    Report eblock(uint64_t physical) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EBLOCK target is not a valid EPC page", physical);
        }
        workflow->epcm.blocked = true;
        workflow->block_sequence = next_event_sequence();
        if (workflow->state == WorkflowState::Active ||
            workflow->state == WorkflowState::PermissionRestricting ||
            workflow->state == WorkflowState::TrimPrepared) {
            workflow->state = WorkflowState::Blocked;
        }
        return Report{};
    }

    Report etrack(uint64_t physical, const std::vector<uint64_t>& active_thread_ids) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "ETRACK target is not a valid EPC page", physical);
        }
        if (workflow->state == WorkflowState::Removed ||
            workflow->state == WorkflowState::WrittenBack) {
            return failure(IssueCode::PageStateInvalid,
                           "ETRACK cannot target a reclaimed page", physical);
        }

        const uint64_t epoch = next_epoch_++;
        const uint64_t sequence = next_event_sequence();
        TrackSession session;
        session.epoch = epoch;
        session.secs_physical = workflow->epcm.enclave_secs;
        for (uint64_t thread_id : active_thread_ids) {
            session.active_threads.insert(thread_id);
        }
        session.quiesced = session.active_threads.empty();
        sessions_.emplace(epoch, session);

        workflow->track_epoch = epoch;
        workflow->etrack_issued = true;
        workflow->track_sequence = sequence;
        workflow->remaining_threads = session.active_threads;
        workflow->state = session.quiesced ? WorkflowState::TrackQuiesced
                                           : WorkflowState::TrackAwaitingExit;
        return Report{};
    }

    Report thread_exit(uint64_t epoch, uint64_t thread_id) {
        auto session_it = sessions_.find(epoch);
        if (session_it == sessions_.end()) {
            return failure(IssueCode::SequenceOrderViolation,
                           "unknown ETRACK epoch", epoch);
        }

        TrackSession& session = session_it->second;
        session.active_threads.erase(thread_id);
        session.exited_threads.insert(thread_id);
        if (session.active_threads.empty()) {
            session.quiesced = true;
        }

        for (auto& entry : pages_) {
            PageWorkflow& workflow = entry.second;
            if (workflow.track_epoch != epoch) {
                continue;
            }
            workflow.remaining_threads = session.active_threads;
            workflow.state = session.quiesced ? WorkflowState::TrackQuiesced
                                              : WorkflowState::TrackAwaitingExit;
        }
        return Report{};
    }

    Report accept_trim(uint64_t physical) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EACCEPT(PT_TRIM) target is not a valid EPC page",
                           physical);
        }
        if (workflow->epcm.type != PageType::Trim) {
            return failure(IssueCode::SequenceOrderViolation,
                           "EACCEPT(PT_TRIM) requires PT_TRIM", physical);
        }
        const TrackSession* session = find_session(workflow->track_epoch);
        if (!workflow->etrack_issued) {
            return failure(IssueCode::EtrackRequired,
                           "ETRACK must precede EACCEPT(PT_TRIM)", physical);
        }
        if (session == nullptr || !session->quiesced) {
            return failure(IssueCode::OldEpochThreadsActive,
                           "old-epoch thread exit must complete before EACCEPT(PT_TRIM)",
                           physical);
        }

        workflow->trim_accepted = true;
        workflow->epcm.modified = false;
        workflow->epcm.pending = false;
        workflow->epcm.restriction_in_progress = false;
        workflow->state = WorkflowState::TrackQuiesced;
        return Report{};
    }

    Report eremove(uint64_t physical) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr) {
            return failure(IssueCode::PageStateInvalid,
                           "EREMOVE target is not tracked", physical);
        }
        if (!workflow->epcm.valid) {
            return failure(IssueCode::OperationConflict,
                           "EPC page was already removed", physical);
        }

        ReclamationGate gate = make_gate(*workflow);
        Report gate_report = audit_reclamation_gate(gate, ReclamationKind::ERemove);
        if (!gate_report.ok()) {
            return gate_report;
        }
        if (workflow->epcm.type == PageType::Trim &&
            (workflow->modt_sequence == 0 ||
             workflow->modt_sequence >= workflow->track_sequence ||
             workflow->block_sequence == 0 ||
             workflow->block_sequence >= workflow->track_sequence)) {
            return failure(IssueCode::SequenceOrderViolation,
                           "EMODT and EBLOCK must complete before ETRACK",
                           physical);
        }

        workflow->epcm.valid = false;
        workflow->epcm.type = PageType::Invalid;
        workflow->epcm.permissions = kPermNone;
        workflow->epcm.pending = false;
        workflow->epcm.modified = false;
        workflow->epcm.blocked = false;
        workflow->epcm.restriction_in_progress = false;
        workflow->state = WorkflowState::Removed;
        workflow->remaining_threads.clear();
        return Report{};
    }

    Report ewb(uint64_t physical) {
        PageWorkflow* workflow = find_page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return failure(IssueCode::PageStateInvalid,
                           "EWB target is not a valid EPC page", physical);
        }

        ReclamationGate gate = make_gate(*workflow);
        Report gate_report = audit_reclamation_gate(gate, ReclamationKind::EWriteBack);
        if (!gate_report.ok()) {
            return gate_report;
        }
        if (workflow->block_sequence == 0 ||
            workflow->block_sequence >= workflow->track_sequence) {
            return failure(IssueCode::SequenceOrderViolation,
                           "EBLOCK must complete before ETRACK for EWB",
                           physical);
        }

        workflow->epcm.blocked = false;
        workflow->state = WorkflowState::WrittenBack;
        workflow->remaining_threads.clear();
        return Report{};
    }

    const PageWorkflow* page(uint64_t physical) const {
        auto it = pages_.find(physical);
        return it == pages_.end() ? nullptr : &it->second;
    }

    const TrackSession* session(uint64_t epoch) const {
        return find_session(epoch);
    }

    bool reclaim_allowed(uint64_t physical, ReclamationKind kind) const {
        const PageWorkflow* workflow = page(physical);
        if (workflow == nullptr || !workflow->epcm.valid) {
            return false;
        }
        return audit_reclamation_gate(make_gate(*workflow), kind).ok();
    }

private:
    static Report failure(IssueCode code,
                         const std::string& message,
                         uint64_t address = 0,
                         const std::string& context = {}) {
        Report report;
        report.add(code, message, address, context);
        return report;
    }

    PageWorkflow* find_page(uint64_t physical) {
        auto it = pages_.find(physical);
        return it == pages_.end() ? nullptr : &it->second;
    }

    const TrackSession* find_session(uint64_t epoch) const {
        auto it = sessions_.find(epoch);
        return it == sessions_.end() ? nullptr : &it->second;
    }

    ReclamationGate make_gate(const PageWorkflow& workflow) const {
        ReclamationGate gate;
        gate.etrack_issued = workflow.etrack_issued;
        gate.etrack_completed = workflow.etrack_issued;
        gate.epoch = workflow.track_epoch;
        gate.remaining_old_epoch_threads = workflow.remaining_threads.size();
        const TrackSession* session = find_session(workflow.track_epoch);
        gate.old_epoch_quiesced = session != nullptr && session->quiesced;
        gate.page_blocked = workflow.epcm.blocked;
        gate.trim_page = workflow.epcm.type == PageType::Trim;
        gate.trim_accepted = workflow.trim_accepted;
        return gate;
    }

    Policy policy_{};
    std::map<uint64_t, Secs> secs_;
    std::map<uint64_t, PageWorkflow> pages_;
    std::map<uint64_t, TrackSession> sessions_;
    uint64_t next_epoch_ = 1;
    uint64_t event_sequence_ = 0;

    uint64_t next_event_sequence() {
        return ++event_sequence_;
    }
};

} // namespace sgx_verify

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tdx {

using TdId = std::uint64_t;
using Frame = std::uint64_t;
using Gpa = std::uint64_t;
using Epoch = std::uint64_t;
using VcpuId = std::uint32_t;

inline constexpr std::uint64_t kSize4K = 1ULL << 12U;
inline constexpr std::uint64_t kSize2M = 1ULL << 21U;
inline constexpr std::uint64_t kSize1G = 1ULL << 30U;
inline constexpr std::size_t kEntriesPerTable = 512U;

enum class PageType : std::uint8_t {
    PT_NDA,
    PT_RSVD,
    PT_REG,
    PT_TDR,
    PT_TDCX,
    PT_TDVPR,
    PT_EPT,
};

enum class PamtLevel : std::uint8_t {
    LEVEL_1G,
    LEVEL_2M,
    LEVEL_4K,
};

enum class SeptMode : std::uint8_t {
    LEVEL_4,
    LEVEL_5,
};

enum class SeptState : std::uint8_t {
    FREE,
    PENDING,
    MAPPED,
    BLOCKED,
    REMOVED,
};

enum class SeptPageSize : std::uint8_t {
    SIZE_4K,
    SIZE_2M,
    SIZE_1G,
};

enum class SeamcallOp : std::uint8_t {
    PAGE_ADD,
    PAGE_AUG,
    PROMOTE,
    DEMOTE,
    BLOCK,
    UNBLOCK,
    MEM_TRACK,
    TRACK = MEM_TRACK,
    REMOVE,
    RECLAIM_SEPT_PAGE,
};

enum class ViolationCode : std::uint8_t {
    NONE,
    INVALID_ARGUMENT,
    INVALID_TD,
    INVALID_PAGE_TYPE,
    MISALIGNED_FRAME,
    MISALIGNED_GPA,
    GPA_OUT_OF_RANGE,
    SHARED_BIT_IN_PRIVATE,
    PAGE_NOT_FREE,
    CROSS_TD_ALIAS,
    ALREADY_MAPPED,
    MISSING_CHILD,
    CHILD_STATE_NOT_MAPPED,
    CHILD_NOT_CONTIGUOUS,
    INCONSISTENT_CHILD,
    PERMISSION_MISMATCH,
    ILLEGAL_STATE_TRANSITION,
    EPOCH_MISMATCH,
    EPOCH_NOT_INCREMENTED,
    ACTIVE_VCPU_IN_OLD_EPOCH,
    NONEMPTY_SEPT_TABLE,
    UNKNOWN_SEPT_TABLE,
    FRAME_MISMATCH,
    PAGE_SIZE_MISMATCH,
    INTERNAL_ERROR,
};

inline constexpr SeamcallOp TDH_MEM_PAGE_ADD = SeamcallOp::PAGE_ADD;
inline constexpr SeamcallOp TDH_MEM_PAGE_AUG = SeamcallOp::PAGE_AUG;
inline constexpr SeamcallOp TDH_MEM_PAGE_PROMOTE = SeamcallOp::PROMOTE;
inline constexpr SeamcallOp TDH_MEM_PAGE_DEMOTE = SeamcallOp::DEMOTE;
inline constexpr SeamcallOp TDH_MEM_TRACK = SeamcallOp::MEM_TRACK;
inline constexpr SeamcallOp TDH_MEM_PAGE_REMOVE = SeamcallOp::REMOVE;

struct SeptPermissions {
    bool read{true};
    bool write{true};
    bool execute{false};
    bool user{false};

    friend bool operator==(const SeptPermissions& lhs,
                           const SeptPermissions& rhs) noexcept {
        return lhs.read == rhs.read && lhs.write == rhs.write &&
               lhs.execute == rhs.execute && lhs.user == rhs.user;
    }

    friend bool operator!=(const SeptPermissions& lhs,
                           const SeptPermissions& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct VcpuEpoch {
    VcpuId id{0};
    Epoch epoch{0};
};

struct TlbEpochEvidence {
    Epoch blocked_epoch{0};
    Epoch current_epoch{0};
    Epoch call_epoch{0};
    std::uint64_t tracks_since_block{0};
    bool tracked_after_block{false};
    std::vector<VcpuEpoch> active_vcpus;
    std::vector<VcpuEpoch> stale_vcpus;
};

struct Violation {
    ViolationCode code{ViolationCode::NONE};
    SeamcallOp operation{SeamcallOp::PAGE_ADD};
    std::size_t step_index{0};
    TdId td{0};
    Frame conflicting_frame{0};
    Gpa gpa{0};
    std::string detail;
    TlbEpochEvidence tlb;
};

struct StepResult {
    std::size_t step_index{0};
    std::vector<Violation> violations;

    [[nodiscard]] bool ok() const noexcept { return violations.empty(); }
};

struct ValidationReport {
    std::vector<StepResult> steps;
    std::vector<Violation> violations;
    bool stopped_early{false};

    [[nodiscard]] bool ok() const noexcept { return violations.empty(); }

    [[nodiscard]] const Violation* first_violation() const noexcept {
        return violations.empty() ? nullptr : &violations.front();
    }
};

struct TdxConfig {
    SeptMode sept_mode{SeptMode::LEVEL_4};
    std::uint8_t shared_bit_position{47U};
    std::size_t max_violations_per_step{32U};
    bool stop_on_first_error{true};

    [[nodiscard]] static TdxConfig for_sept_mode(SeptMode mode) noexcept {
        TdxConfig config;
        config.sept_mode = mode;
        config.shared_bit_position =
            mode == SeptMode::LEVEL_4 ? std::uint8_t{47U}
                                      : std::uint8_t{51U};
        return config;
    }

    [[nodiscard]] static TdxConfig four_level() noexcept {
        return for_sept_mode(SeptMode::LEVEL_4);
    }

    [[nodiscard]] static TdxConfig five_level() noexcept {
        return for_sept_mode(SeptMode::LEVEL_5);
    }
};

struct Seamcall {
    SeamcallOp op{SeamcallOp::PAGE_ADD};
    TdId td{0};
    Gpa gpa{0};
    Frame hpa{0};
    SeptPageSize page_size{SeptPageSize::SIZE_4K};
    PageType allocate_as{PageType::PT_REG};
    SeptState initial_state{SeptState::MAPPED};
    SeptPermissions permissions{};
    Epoch epoch{0};
    bool map_sept{true};
    bool enforce_permissions{false};
};

[[nodiscard]] constexpr std::uint64_t page_size_bytes(
    SeptPageSize size) noexcept {
    switch (size) {
        case SeptPageSize::SIZE_4K:
            return kSize4K;
        case SeptPageSize::SIZE_2M:
            return kSize2M;
        case SeptPageSize::SIZE_1G:
            return kSize1G;
    }
    return 0;
}

[[nodiscard]] constexpr std::uint64_t pamt_level_bytes(
    PamtLevel level) noexcept {
    switch (level) {
        case PamtLevel::LEVEL_1G:
            return kSize1G;
        case PamtLevel::LEVEL_2M:
            return kSize2M;
        case PamtLevel::LEVEL_4K:
            return kSize4K;
    }
    return 0;
}

[[nodiscard]] constexpr const char* to_string(PageType value) noexcept {
    switch (value) {
        case PageType::PT_NDA:
            return "PT_NDA";
        case PageType::PT_RSVD:
            return "PT_RSVD";
        case PageType::PT_REG:
            return "PT_REG";
        case PageType::PT_TDR:
            return "PT_TDR";
        case PageType::PT_TDCX:
            return "PT_TDCX";
        case PageType::PT_TDVPR:
            return "PT_TDVPR";
        case PageType::PT_EPT:
            return "PT_EPT";
    }
    return "PT_UNKNOWN";
}

[[nodiscard]] constexpr const char* to_string(PamtLevel value) noexcept {
    switch (value) {
        case PamtLevel::LEVEL_1G:
            return "1G";
        case PamtLevel::LEVEL_2M:
            return "2M";
        case PamtLevel::LEVEL_4K:
            return "4K";
    }
    return "unknown";
}

[[nodiscard]] constexpr const char* to_string(SeptState value) noexcept {
    switch (value) {
        case SeptState::FREE:
            return "FREE";
        case SeptState::PENDING:
            return "PENDING";
        case SeptState::MAPPED:
            return "MAPPED";
        case SeptState::BLOCKED:
            return "BLOCKED";
        case SeptState::REMOVED:
            return "REMOVED";
    }
    return "unknown";
}

[[nodiscard]] constexpr const char* to_string(SeptPageSize value) noexcept {
    switch (value) {
        case SeptPageSize::SIZE_4K:
            return "4K";
        case SeptPageSize::SIZE_2M:
            return "2M";
        case SeptPageSize::SIZE_1G:
            return "1G";
    }
    return "unknown";
}

[[nodiscard]] constexpr const char* to_string(SeamcallOp value) noexcept {
    switch (value) {
        case SeamcallOp::PAGE_ADD:
            return "TDH.MEM.PAGE.ADD";
        case SeamcallOp::PAGE_AUG:
            return "TDH.MEM.PAGE.AUG";
        case SeamcallOp::PROMOTE:
            return "TDH.MEM.PAGE.PROMOTE";
        case SeamcallOp::DEMOTE:
            return "TDH.MEM.PAGE.DEMOTE";
        case SeamcallOp::BLOCK:
            return "TDH.MEM.RANGE.BLOCK";
        case SeamcallOp::UNBLOCK:
            return "TDH.MEM.RANGE.UNBLOCK";
        case SeamcallOp::MEM_TRACK:
            return "TDH.MEM.TRACK";
        case SeamcallOp::REMOVE:
            return "TDH.MEM.PAGE.REMOVE";
        case SeamcallOp::RECLAIM_SEPT_PAGE:
            return "VMM.SEPT.PAGE.RECLAIM";
    }
    return "unknown";
}

[[nodiscard]] constexpr const char* to_string(ViolationCode value) noexcept {
    switch (value) {
        case ViolationCode::NONE:
            return "NONE";
        case ViolationCode::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case ViolationCode::INVALID_TD:
            return "INVALID_TD";
        case ViolationCode::INVALID_PAGE_TYPE:
            return "INVALID_PAGE_TYPE";
        case ViolationCode::MISALIGNED_FRAME:
            return "MISALIGNED_FRAME";
        case ViolationCode::MISALIGNED_GPA:
            return "MISALIGNED_GPA";
        case ViolationCode::GPA_OUT_OF_RANGE:
            return "GPA_OUT_OF_RANGE";
        case ViolationCode::SHARED_BIT_IN_PRIVATE:
            return "SHARED_BIT_IN_PRIVATE";
        case ViolationCode::PAGE_NOT_FREE:
            return "PAGE_NOT_FREE";
        case ViolationCode::CROSS_TD_ALIAS:
            return "CROSS_TD_ALIAS";
        case ViolationCode::ALREADY_MAPPED:
            return "ALREADY_MAPPED";
        case ViolationCode::MISSING_CHILD:
            return "MISSING_CHILD";
        case ViolationCode::CHILD_STATE_NOT_MAPPED:
            return "CHILD_STATE_NOT_MAPPED";
        case ViolationCode::CHILD_NOT_CONTIGUOUS:
            return "CHILD_NOT_CONTIGUOUS";
        case ViolationCode::INCONSISTENT_CHILD:
            return "INCONSISTENT_CHILD";
        case ViolationCode::PERMISSION_MISMATCH:
            return "PERMISSION_MISMATCH";
        case ViolationCode::ILLEGAL_STATE_TRANSITION:
            return "ILLEGAL_STATE_TRANSITION";
        case ViolationCode::EPOCH_MISMATCH:
            return "EPOCH_MISMATCH";
        case ViolationCode::EPOCH_NOT_INCREMENTED:
            return "EPOCH_NOT_INCREMENTED";
        case ViolationCode::ACTIVE_VCPU_IN_OLD_EPOCH:
            return "ACTIVE_VCPU_IN_OLD_EPOCH";
        case ViolationCode::NONEMPTY_SEPT_TABLE:
            return "NONEMPTY_SEPT_TABLE";
        case ViolationCode::UNKNOWN_SEPT_TABLE:
            return "UNKNOWN_SEPT_TABLE";
        case ViolationCode::FRAME_MISMATCH:
            return "FRAME_MISMATCH";
        case ViolationCode::PAGE_SIZE_MISMATCH:
            return "PAGE_SIZE_MISMATCH";
        case ViolationCode::INTERNAL_ERROR:
            return "INTERNAL_ERROR";
    }
    return "unknown";
}

[[nodiscard]] constexpr bool is_4k_aligned(std::uint64_t value) noexcept {
    return (value & (kSize4K - 1U)) == 0U;
}

[[nodiscard]] constexpr bool is_aligned(std::uint64_t value,
                                        std::uint64_t alignment) noexcept {
    return alignment != 0U && (value & (alignment - 1U)) == 0U;
}

}  // namespace tdx

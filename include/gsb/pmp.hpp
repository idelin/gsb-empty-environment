#ifndef GSB_PMP_HPP
#define GSB_PMP_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace gsb::pmp {

inline constexpr std::size_t kMaxPmpEntries = 64U;
inline constexpr std::size_t kMaxProtectedRanges = 8U;
inline constexpr std::size_t kMaxAuditIssues = 512U;
inline constexpr std::size_t kMaxAuditSegments = (2U * kMaxPmpEntries) + 2U;
inline constexpr std::uint8_t kNoEntry = 0xFFU;

inline constexpr std::uint8_t kPmpR = 0x01U;
inline constexpr std::uint8_t kPmpW = 0x02U;
inline constexpr std::uint8_t kPmpX = 0x04U;
inline constexpr std::uint8_t kPmpAMask = 0x18U;
inline constexpr std::uint8_t kPmpReservedMask = 0x60U;
inline constexpr std::uint8_t kPmpL = 0x80U;

inline constexpr std::uint64_t kMseccfgMml = 1ULL << 0U;
inline constexpr std::uint64_t kMseccfgMmwp = 1ULL << 1U;
inline constexpr std::uint64_t kMseccfgRlb = 1ULL << 2U;
inline constexpr std::uint64_t kMseccfgKnownMask =
    kMseccfgMml | kMseccfgMmwp | kMseccfgRlb;

enum class AddressMode : std::uint8_t {
    Off = 0U,
    Tor = 1U,
    Na4 = 2U,
    Napot = 3U,
};

enum class Privilege : std::uint8_t {
    Machine,
    Supervisor,
    User,
};

enum class AccessType : std::uint8_t {
    Read,
    Write,
    Execute,
};

enum class DecodeStatus : std::uint8_t {
    Ok,
    Off,
    TorZeroWidth,
    TorReversed,
    AddressOverflow,
};

enum class Severity : std::uint8_t {
    Warning,
    Error,
};

enum class IssueKind : std::uint8_t {
    ReservedConfigBits,
    ReservedWriteWithoutRead,
    TorZeroWidth,
    TorReversed,
    AddressOverflow,
    SharedWritableRegion,
    SharedExecutableRegion,
    ShadowedLockedRegion,
    FirmwareCodeUnprotected,
    FirmwareCodeNotLocked,
    FirmwareCodeNotReadOnlyExecutable,
    FirmwareCodeExposedToLowerPrivilege,
    SecretRegionNotLocked,
    SecretExposedToLowerPrivilege,
    DefaultAllowGap,
    RlbEnabled,
};

enum class AccessDecision : std::uint8_t {
    Allowed,
    DeniedNoMatch,
    DeniedPermission,
    InvalidPolicy,
};

enum class WriteStatus : std::uint8_t {
    Applied,
    PartiallyApplied,
    OutOfRange,
    InvalidReservedBits,
    InvalidReservedEncoding,
    IgnoredLocked,
    IgnoredExecutableLockedRule,
    IgnoredSticky,
};

struct Permissions {
    bool read = false;
    bool write = false;
    bool execute = false;

    [[nodiscard]] constexpr bool any() const noexcept {
        return read || write || execute;
    }
};

struct EffectivePermissions {
    Permissions machine{};
    Permissions supervisor_user{};
    bool reserved_encoding = false;
    bool shared_writable = false;
    bool shared_executable = false;
};

struct Mseccfg {
    bool mml = false;
    bool mmwp = false;
    bool rlb = false;

    [[nodiscard]] constexpr std::uint64_t bits() const noexcept {
        return (mml ? kMseccfgMml : 0ULL) |
               (mmwp ? kMseccfgMmwp : 0ULL) |
               (rlb ? kMseccfgRlb : 0ULL);
    }

    [[nodiscard]] static constexpr Mseccfg from_bits(
        std::uint64_t value) noexcept {
        return Mseccfg{
            (value & kMseccfgMml) != 0ULL,
            (value & kMseccfgMmwp) != 0ULL,
            (value & kMseccfgRlb) != 0ULL,
        };
    }
};

// Half-open physical address range. end_is_top denotes the exclusive
// endpoint 2^64, which cannot be represented by a uint64_t.
struct AddressRange {
    std::uint64_t begin = 0U;
    std::uint64_t end = 0U;
    bool end_is_top = false;

    [[nodiscard]] constexpr bool empty() const noexcept {
        return !end_is_top && begin == end;
    }

    [[nodiscard]] constexpr bool contains(std::uint64_t address) const noexcept {
        if (address < begin) {
            return false;
        }
        return end_is_top || address < end;
    }

    [[nodiscard]] static constexpr AddressRange full() noexcept {
        return AddressRange{0U, 0U, true};
    }

    [[nodiscard]] static constexpr AddressRange make(
        std::uint64_t begin, std::uint64_t end) noexcept {
        return AddressRange{begin, end, false};
    }
};

struct DecodedRegion {
    DecodeStatus status = DecodeStatus::Off;
    AddressMode mode = AddressMode::Off;
    AddressRange range{};
    bool saturated_to_full_space = false;

    [[nodiscard]] constexpr bool valid() const noexcept {
        return status == DecodeStatus::Ok;
    }
};

struct PmpConfig {
    std::array<std::uint8_t, kMaxPmpEntries> cfg{};
    std::array<std::uint64_t, kMaxPmpEntries> addr{};
    Mseccfg mseccfg{};

    void clear() noexcept;

    [[nodiscard]] bool set_entry(
        std::size_t index,
        std::uint8_t cfg_value,
        std::uint64_t addr_value) noexcept;

    [[nodiscard]] WriteStatus write_pmpcfg(
        std::size_t index,
        std::uint8_t value) noexcept;

    [[nodiscard]] WriteStatus write_pmpaddr(
        std::size_t index,
        std::uint64_t value) noexcept;

    [[nodiscard]] WriteStatus write_mseccfg(std::uint64_t value) noexcept;

    [[nodiscard]] bool any_locked_entry() const noexcept;
};

[[nodiscard]] AddressMode decode_address_mode(std::uint8_t cfg) noexcept;

[[nodiscard]] DecodedRegion decode_region(
    const PmpConfig& config,
    std::size_t index) noexcept;

[[nodiscard]] EffectivePermissions evaluate_permissions(
    std::uint8_t cfg,
    const Mseccfg& mseccfg) noexcept;

[[nodiscard]] const char* to_string(IssueKind kind) noexcept;
[[nodiscard]] const char* to_string(WriteStatus status) noexcept;
[[nodiscard]] const char* to_string(AccessDecision decision) noexcept;

struct AccessCheck {
    AccessDecision decision = AccessDecision::DeniedNoMatch;
    bool matched = false;
    std::uint8_t entry = kNoEntry;

    [[nodiscard]] constexpr bool allowed() const noexcept {
        return decision == AccessDecision::Allowed;
    }
};

struct ProtectedLayout {
    std::array<AddressRange, kMaxProtectedRanges> firmware_code{};
    std::size_t firmware_code_count = 0U;
    std::array<AddressRange, kMaxProtectedRanges> secret_data{};
    std::size_t secret_data_count = 0U;

    [[nodiscard]] bool add_firmware_code(AddressRange range) noexcept;
    [[nodiscard]] bool add_secret_data(AddressRange range) noexcept;
};

struct AuditIssue {
    IssueKind kind = IssueKind::ReservedConfigBits;
    Severity severity = Severity::Error;
    std::uint8_t entry = kNoEntry;
    std::uint8_t related_entry = kNoEntry;
    AddressRange range{};
};

struct SegmentAudit {
    AddressRange range{};
    bool matched = false;
    std::uint8_t entry = kNoEntry;
    EffectivePermissions permissions{};
};

class AuditReport {
public:
    [[nodiscard]] std::size_t issue_count() const noexcept {
        return issue_count_;
    }

    [[nodiscard]] const AuditIssue& issue(std::size_t index) const noexcept {
        return issues_[index];
    }

    [[nodiscard]] std::size_t segment_count() const noexcept {
        return segment_count_;
    }

    [[nodiscard]] const SegmentAudit& segment(std::size_t index) const noexcept {
        return segments_[index];
    }

    [[nodiscard]] bool has(IssueKind kind) const noexcept;
    [[nodiscard]] std::size_t count(IssueKind kind) const noexcept;

    [[nodiscard]] bool truncated() const noexcept {
        return truncated_;
    }

private:
    friend class Auditor;

    void add_issue(const AuditIssue& issue) noexcept;
    void add_segment(const SegmentAudit& segment) noexcept;

    std::array<AuditIssue, kMaxAuditIssues> issues_{};
    std::size_t issue_count_ = 0U;
    std::array<SegmentAudit, kMaxAuditSegments> segments_{};
    std::size_t segment_count_ = 0U;
    bool truncated_ = false;
};

class Auditor {
public:
    explicit Auditor(const PmpConfig& config) noexcept;

    [[nodiscard]] AccessCheck check_access(
        std::uint64_t address,
        Privilege privilege,
        AccessType access) const noexcept;

    [[nodiscard]] AuditReport audit(
        const ProtectedLayout& layout = ProtectedLayout{}) const noexcept;

private:
    PmpConfig config_;
};

}  // namespace gsb::pmp

#endif

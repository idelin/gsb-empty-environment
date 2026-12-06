#ifndef CBASS_FIREWALL_HPP
#define CBASS_FIREWALL_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace cbass {

inline constexpr std::uint64_t kPageSize = 4096ULL;
inline constexpr std::uint8_t kWildcardPrivId = 0xC3U;
inline constexpr std::size_t kPermissionSlotCount = 3;
inline constexpr std::size_t kRegionSlotWordCount = 8;
inline constexpr std::size_t kRegionSlotByteCount = kRegionSlotWordCount * 4;
inline constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

enum class AccessOperation : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

enum PermissionFlag : std::uint16_t {
    PermissionRead = 1U << 0U,
    PermissionWrite = 1U << 1U,
    PermissionExecute = 1U << 2U,
    PermissionSecure = 1U << 3U,
    PermissionNonsecure = 1U << 4U,
    PermissionPrivileged = 1U << 5U,
    PermissionUser = 1U << 6U,
    PermissionDebug = 1U << 7U,
    PermissionData = 1U << 8U,
};

struct PermissionSlot {
    std::uint8_t priv_id = 0;
    std::uint16_t mask = 0;
    bool configured = false;

    constexpr PermissionSlot() noexcept = default;
    constexpr PermissionSlot(std::uint8_t id, std::uint16_t permission_mask) noexcept
        : priv_id(id), mask(permission_mask), configured(true) {}
};

enum ControlFlag : std::uint32_t {
    ControlEnable = 1U << 0U,
    ControlLock = 1U << 1U,
    ControlBackground = 1U << 2U,
    ControlCacheable = 1U << 3U,
    ControlReportSecure = 1U << 4U,
    ControlReportNonsecure = 1U << 5U,
    ControlReportPrivilege = 1U << 6U,
    ControlReportDebug = 1U << 7U,
};

struct Control {
    bool enable = false;
    bool lock = false;
    bool background = false;
    bool cacheable = false;
    bool report_secure_violation = false;
    bool report_nonsecure_violation = false;
    bool report_privilege_violation = false;
    bool report_debug_violation = false;
};

struct RegionConfig {
    Control control{};
    std::uint64_t start_address = 0;
    std::uint64_t end_address = 0;
    std::array<PermissionSlot, kPermissionSlotCount> permissions{};
};

struct AccessRequest {
    std::uint8_t priv_id = 0;
    bool is_secure = true;
    bool is_privileged = false;
    bool is_debug = false;
    AccessOperation operation = AccessOperation::Read;
    std::uint64_t address = 0;
    std::uint64_t length = 0;
};

enum class Reason : std::uint8_t {
    None = 0,
    InvalidLength,
    AddressOverflow,
    InvalidOperation,
    PermissionDenied,
    NoRegion,
    InvalidSlot,
    InvalidPermissionSlot,
    StartAddressUnaligned,
    EndAddressUnaligned,
    StartAfterEnd,
    ForegroundOverlap,
    BackgroundConflict,
    RegionLocked,
    NotOwner,
};

struct AccessDecision {
    bool allowed = false;
    Reason reason = Reason::NoRegion;
    std::size_t slot_index = kNoSlot;
    std::uint64_t fault_page = 0;
    std::size_t segments_checked = 0;
};

struct ConfigResult {
    bool applied = false;
    Reason reason = Reason::None;
    std::size_t slot_index = kNoSlot;
};

struct RegionValidation {
    bool valid = false;
    Reason reason = Reason::None;
};

enum class ViolationType : std::uint8_t {
    BusAccess = 0,
    ConfigurationWrite = 1,
    ViolationClear = 2,
};

struct Violation {
    ViolationType type = ViolationType::BusAccess;
    Reason reason = Reason::None;
    std::uint8_t requester_priv_id = 0;
    std::uint64_t address = 0;
    std::uint64_t length = 0;
    std::size_t slot_index = kNoSlot;
    std::uint64_t sequence = 0;
};

struct FirewallOptions {
    std::size_t region_slots = 8;
    std::optional<std::uint8_t> owner_priv_id;
};

enum class DecodeError : std::uint8_t {
    None = 0,
    ImageTooShort,
};

struct DecodeResult {
    bool ok = false;
    RegionConfig region{};
    DecodeError error = DecodeError::ImageTooShort;
};

Control control_from_word(std::uint32_t word);
std::uint32_t control_to_word(const Control& control);

PermissionSlot permission_from_word(std::uint32_t word);
std::uint32_t permission_to_word(const PermissionSlot& permission);

DecodeResult decode_region_slot_le(const std::uint8_t* bytes,
                                   std::size_t size);

std::array<std::uint8_t, kRegionSlotByteCount> encode_region_slot_le(
    const RegionConfig& region);

RegionValidation validate_region_config(const RegionConfig& region);

class Firewall {
public:
    explicit Firewall(FirewallOptions options = {});
    explicit Firewall(std::size_t region_slots);
    Firewall(std::size_t region_slots, std::uint8_t owner_priv_id);

    Firewall(const Firewall&) = default;
    Firewall& operator=(const Firewall&) = default;

    std::size_t slot_capacity() const noexcept;
    bool is_channelized() const noexcept;
    std::optional<std::uint8_t> owner_priv_id() const noexcept;

    std::optional<RegionConfig> region(std::size_t slot_index) const noexcept;

    ConfigResult write_region(std::size_t slot_index,
                              const RegionConfig& region,
                              std::uint8_t writer_priv_id);
    ConfigResult write_control(std::size_t slot_index,
                               const Control& control,
                               std::uint8_t writer_priv_id);
    ConfigResult write_range(std::size_t slot_index,
                             std::uint64_t start_address,
                             std::uint64_t end_address,
                             std::uint8_t writer_priv_id);
    ConfigResult write_permission(std::size_t slot_index,
                                  std::size_t permission_index,
                                  const PermissionSlot& permission,
                                  std::uint8_t writer_priv_id);
    ConfigResult lock_region(std::size_t slot_index,
                             std::uint8_t writer_priv_id);

    AccessDecision check_access(const AccessRequest& request);

    bool has_violation() const noexcept;
    std::optional<Violation> last_violation() const noexcept;
    std::uint64_t violation_count() const noexcept;

    ConfigResult clear_violation(std::uint8_t writer_priv_id);

private:
    struct RegionEntry {
        bool present = false;
        RegionConfig region{};
    };

    ConfigResult commit_region(std::size_t slot_index,
                               const RegionConfig& candidate,
                               std::uint8_t writer_priv_id,
                               ViolationType violation_type);
    ConfigResult reject_config(std::size_t slot_index, Reason reason,
                               std::uint8_t writer_priv_id,
                               ViolationType violation_type);
    bool is_authorized_writer(std::uint8_t writer_priv_id) const noexcept;
    bool validate_against_peers(std::size_t replaced_slot,
                                const RegionConfig& candidate,
                                Reason& reason) const noexcept;
    const RegionEntry* foreground_for_page(std::uint64_t page) const noexcept;
    const RegionEntry* background_for_page(std::uint64_t page) const noexcept;
    std::optional<std::uint64_t> next_foreground_start_after(
        std::uint64_t page) const noexcept;
    bool permission_allows(const RegionEntry& entry,
                           const AccessRequest& request) const noexcept;
    void latch(ViolationType type, Reason reason,
               std::uint8_t requester_priv_id,
               std::uint64_t address = 0, std::uint64_t length = 0,
               std::size_t slot_index = kNoSlot) noexcept;

    std::vector<RegionEntry> regions_;
    std::optional<std::uint8_t> owner_priv_id_;
    std::optional<Violation> violation_;
    std::uint64_t violation_count_ = 0;
};

std::uint16_t required_permission_mask(const AccessRequest& request) noexcept;

}  // namespace cbass

#endif  // CBASS_FIREWALL_HPP

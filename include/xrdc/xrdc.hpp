#ifndef XRDC_XRDC_HPP
#define XRDC_XRDC_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

namespace xrdc {

using DomainId = std::uint8_t;
using MasterId = std::uint8_t;
using RegionId = std::uint16_t;
using PdacSlotId = std::uint16_t;
using AccessMask = std::uint8_t;

inline constexpr std::size_t kMaxDomains = 16U;
inline constexpr std::uint64_t kMemoryRegionAlignment = 4096U;

inline constexpr AccessMask kAccessNone = 0U;
inline constexpr AccessMask kAccessRead = 1U;
inline constexpr AccessMask kAccessWrite = 2U;
inline constexpr AccessMask kAccessExecute = 4U;
inline constexpr AccessMask kAccessReadWrite = kAccessRead | kAccessWrite;
inline constexpr AccessMask kAccessAll = kAccessRead | kAccessWrite | kAccessExecute;

enum class AccessType : std::uint8_t {
    Read = kAccessRead,
    Write = kAccessWrite,
    Execute = kAccessExecute,
    ReadWrite = kAccessReadWrite,
    All = kAccessAll
};

inline constexpr AccessMask access_mask(AccessType access) noexcept {
    return static_cast<AccessMask>(access);
}

inline constexpr bool mask_grants(AccessMask mask, AccessType access) noexcept {
    const AccessMask required = access_mask(access);
    return required != kAccessNone && (mask & required) == required;
}

enum class StatusCode : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    InvalidAccessMask,
    InvalidAccessType,
    DomainOutOfRange,
    InvalidSecurityAttribute,
    InvalidLockRegister,
    RangeOverflow,
    EmptyRegion,
    UnalignedRegion,
    MasterNotFound,
    RegionNotFound,
    RegionAlreadyExists,
    PeripheralNotFound,
    PeripheralAlreadyExists,
    PeripheralUnavailable,
    SecurityConfigurationLocked,
    IrreversibleLock,
    LockNotEnabled,
    AddressUnmapped,
    IncompleteMapping,
    AccessDenied,
    PeripheralAccessDenied,
    SemaphoreBusy,
    SemaphoreNotOwned,
    SemaphoreDisabled
};

const char* status_message(StatusCode status) noexcept;
inline constexpr bool status_ok(StatusCode status) noexcept {
    return status == StatusCode::Ok;
}

enum class SecurityAttribute : std::uint8_t {
    ForceSecure = 0U,
    ForceNonSecure = 1U,
    MasterSecure = 2U,
    MasterSecure1 = 3U
};

inline constexpr bool is_secure(SecurityAttribute attribute) noexcept {
    return attribute != SecurityAttribute::ForceNonSecure;
}

namespace mda_bits {

inline constexpr std::uint32_t kDidShift = 0U;
inline constexpr std::uint32_t kDidMask = 0x0000000FU;
inline constexpr std::uint32_t kPaShift = 4U;
inline constexpr std::uint32_t kPaMask = 0x00000010U;
inline constexpr std::uint32_t kSaShift = 5U;
inline constexpr std::uint32_t kSaMask = 0x00000060U;

} // namespace mda_bits

struct MasterDomainAssignment {
    DomainId did = 0U;
    bool privileged = false;
    SecurityAttribute security = SecurityAttribute::ForceNonSecure;

    bool secure() const noexcept {
        return is_secure(security);
    }
};

MasterDomainAssignment decode_mda(std::uint32_t register_value) noexcept;
std::uint32_t encode_mda(const MasterDomainAssignment& assignment) noexcept;
StatusCode validate_mda(const MasterDomainAssignment& assignment) noexcept;

struct MemoryRegion {
    std::uint64_t start = 0U;
    std::uint64_t end = 0U;
    std::array<AccessMask, kMaxDomains> permissions{};
    bool valid = false;

    AccessMask permissions_for(DomainId domain) const noexcept {
        if (domain >= kMaxDomains) {
            return kAccessNone;
        }
        return permissions[static_cast<std::size_t>(domain)];
    }
};

StatusCode validate_region(const MemoryRegion& region) noexcept;

struct PdacSlot {
    std::array<AccessMask, kMaxDomains> permissions{};
    bool valid = false;
    bool semaphore_required = true;

    AccessMask permissions_for(DomainId domain) const noexcept {
        if (domain >= kMaxDomains) {
            return kAccessNone;
        }
        return permissions[static_cast<std::size_t>(domain)];
    }
};

StatusCode validate_pdac_slot(const PdacSlot& slot) noexcept;

namespace lock_bits {

inline constexpr std::uint32_t kGvldBit = 1U << 0U;
inline constexpr std::uint32_t kLk1Bit = 1U << 1U;
inline constexpr std::uint32_t kLk2Bit = 1U << 2U;
inline constexpr std::uint32_t kValidMask =
    kGvldBit | kLk1Bit | kLk2Bit;

} // namespace lock_bits

struct LockStateBits {
    bool gvld = false;
    bool lk1 = false;
    bool lk2 = false;

    std::uint32_t raw() const noexcept;
};

inline bool operator==(const LockStateBits& lhs, const LockStateBits& rhs) noexcept {
    return lhs.gvld == rhs.gvld && lhs.lk1 == rhs.lk1 && lhs.lk2 == rhs.lk2;
}

inline bool operator!=(const LockStateBits& lhs, const LockStateBits& rhs) noexcept {
    return !(lhs == rhs);
}

std::optional<LockStateBits> decode_lock_register(std::uint32_t register_value) noexcept;

class LockStateMachine {
public:
    LockStateBits state() const noexcept {
        return state_;
    }

    bool configuration_writable() const noexcept;

    StatusCode write_register(std::uint32_t register_value) noexcept;
    StatusCode write(const LockStateBits& desired) noexcept;

    StatusCode set_gvld(bool enabled) noexcept;
    StatusCode raise_lk1() noexcept;
    StatusCode clear_lk1() noexcept;
    StatusCode raise_lk2() noexcept;

private:
    LockStateBits state_{};
};

struct ArbitrationResult {
    StatusCode status = StatusCode::Ok;
    AccessMask granted = kAccessNone;

    bool allowed() const noexcept {
        return status_ok(status);
    }
};

class XrdcController {
public:
    StatusCode configure_master(MasterId master,
                                const MasterDomainAssignment& assignment);
    StatusCode write_mda_register(MasterId master, std::uint32_t register_value);
    StatusCode remove_master(MasterId master);

    std::optional<MasterDomainAssignment> master_assignment(MasterId master) const;
    std::optional<std::uint32_t> mda_register(MasterId master) const;

    StatusCode add_region(RegionId region, const MemoryRegion& descriptor);
    StatusCode update_region(RegionId region, const MemoryRegion& descriptor);
    StatusCode remove_region(RegionId region);

    std::optional<MemoryRegion> region(RegionId region) const;
    std::size_t region_count() const noexcept;

    StatusCode add_peripheral(PdacSlotId slot, const PdacSlot& descriptor);
    StatusCode update_peripheral(PdacSlotId slot, const PdacSlot& descriptor);
    StatusCode remove_peripheral(PdacSlotId slot);

    std::optional<PdacSlot> peripheral(PdacSlotId slot) const;
    std::optional<DomainId> semaphore_owner(PdacSlotId slot) const;

    StatusCode write_lock_register(std::uint32_t register_value);
    StatusCode set_gvld(bool enabled);
    StatusCode raise_lk1();
    StatusCode clear_lk1();
    StatusCode raise_lk2();

    LockStateBits lock_state() const noexcept;

    AccessMask effective_permissions(DomainId domain,
                                     std::uint64_t address) const noexcept;

    ArbitrationResult arbitrate_memory(MasterId master,
                                       std::uint64_t address,
                                       std::uint64_t size,
                                       AccessType access) const;

    ArbitrationResult arbitrate_peripheral(MasterId master,
                                           PdacSlotId slot,
                                           AccessType access) const;

    ArbitrationResult acquire_peripheral(MasterId master, PdacSlotId slot);
    ArbitrationResult release_peripheral(MasterId master, PdacSlotId slot);

private:
    struct PeripheralState {
        PdacSlot descriptor{};
        std::optional<DomainId> semaphore_owner;
    };

    StatusCode configuration_write_status() const noexcept;
    const MasterDomainAssignment* find_master(MasterId master) const;
    const PeripheralState* find_peripheral(PdacSlotId slot) const;

    std::map<MasterId, MasterDomainAssignment> masters_;
    std::map<RegionId, MemoryRegion> regions_;
    std::map<PdacSlotId, PeripheralState> peripherals_;
    LockStateMachine locks_;
};

} // namespace xrdc

#endif

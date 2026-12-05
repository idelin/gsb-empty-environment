#pragma once

#include "esp_security/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace esp_security {

enum class PmsFault : std::uint8_t {
    None = 0,
    InvalidRegion,
    InvalidConfiguration,
    SplitOrderViolation,
    Locked,
    InvalidPermission,
    InvalidAccess,
    AddressOverflow,
    Unmapped,
    PermissionDenied,
    RegionMaskDenied,
};

struct PmsResult {
    bool accepted{false};
    PmsFault fault{PmsFault::None};
    Address fault_address{0};
    RegionId fault_region{RegionId::Count};
    RegionMask touched_regions{0};
    bool crossed_boundary{false};

    explicit constexpr operator bool() const noexcept { return accepted; }

    static constexpr PmsResult success(RegionMask touched = 0,
                                       bool crossed = false) noexcept {
        return PmsResult{true, PmsFault::None, 0, RegionId::Count, touched,
                         crossed};
    }

    static constexpr PmsResult reject(PmsFault reason) noexcept {
        return PmsResult{false, reason, 0, RegionId::Count, 0, false};
    }
};

struct RegionGeometry {
    Address base{0};
    std::uint64_t end{0};
    bool configured{false};
};

struct RegionView {
    RegionId id{RegionId::Count};
    RegionGeometry geometry{};
    std::array<PermissionMask, 2> permissions{};
};

/**
 * Permission Management System model.
 *
 * Address ranges are half-open [base, end). A multi-byte access is checked
 * segment by segment. If any touched segment rejects the access, the whole
 * access is denied; no partially committed access is reported.
 */
class PermissionManager {
public:
    PermissionManager() noexcept;

    [[nodiscard]] bool locked() const noexcept { return locked_; }
    [[nodiscard]] PmsFault lastFault() const noexcept { return last_fault_; }

    [[nodiscard]] RegionGeometry geometry(RegionId region) const noexcept;
    [[nodiscard]] PermissionMask permissions(RegionId region,
                                             World world) const noexcept;
    [[nodiscard]] std::optional<RegionId>
    regionAt(Address address) const noexcept;

    [[nodiscard]] Address iram0Split0() const noexcept { return iram0_split0_; }
    [[nodiscard]] Address iram0Split1() const noexcept { return iram0_split1_; }
    [[nodiscard]] Address dram0Split() const noexcept { return dram0_split_; }

    /**
     * Program IRAM0 SPLITADDR_0/1. The resulting three segments are
     * [base, split0), [split0, split1), [split1, end).
     */
    PmsResult configureIram0(Address base, std::size_t size, Address split0,
                             Address split1);

    /** Program DRAM0 SPLITADDR. The two segments are split by the boundary. */
    PmsResult configureDram0(Address base, std::size_t size, Address split);

    PmsResult configureFlash(Address base, std::size_t size);
    PmsResult configurePeripheral(Address base, std::size_t size);

    /** Set independent World0/World1 R/W/X permission bits for one segment. */
    PmsResult setPermissions(RegionId region, World world,
                             PermissionMask permission);

    /** Write PMS_LOCK. Every later configuration/permission write is rejected. */
    PmsResult lockPms();

    /**
     * Check one access. allowed_sram_regions is the per-master SRAM mask
     * (for example a GDMA channel mask); non-SRAM regions are unaffected.
     */
    PmsResult checkAccess(World world, Address address, std::size_t size,
                          AccessType access,
                          RegionMask allowed_sram_regions = kSramRegionMask);

    /** Hardware cold reset: restores the default map, permissions and lock. */
    void coldReset() noexcept;

private:
    struct Segment {
        RegionGeometry geometry{};
        std::array<PermissionMask, 2> permissions{kPermNone, kPermNone};
    };

    void installDefaultMap() noexcept;
    PmsResult reject(PmsFault fault, Address address = 0,
                     RegionId region = RegionId::Count,
                     RegionMask touched = 0,
                     bool crossed = false) noexcept;
    [[nodiscard]] static bool validWorld(World world) noexcept;
    [[nodiscard]] static bool validPermission(PermissionMask permission) noexcept;
    [[nodiscard]] static bool rangeFits(Address base, std::size_t size,
                                        std::uint64_t *end) noexcept;
    [[nodiscard]] static std::size_t permissionIndex(World world) noexcept;

    std::array<Segment, kRegionCount> segments_{};
    Address iram0_split0_{0};
    Address iram0_split1_{0};
    Address dram0_split_{0};
    bool locked_{false};
    PmsFault last_fault_{PmsFault::None};
};

} // namespace esp_security

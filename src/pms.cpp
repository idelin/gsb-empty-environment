#include "esp_security/pms.hpp"

#include <algorithm>

namespace esp_security {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32;
constexpr RegionId kNoRegion = RegionId::Count;

std::size_t regionIndex(RegionId region) noexcept {
    return static_cast<std::size_t>(region);
}

bool intersects(const RegionGeometry &geometry, Address base,
                std::uint64_t end) noexcept {
    return geometry.configured && geometry.base < end &&
           static_cast<std::uint64_t>(base) < geometry.end;
}

} // namespace

PermissionManager::PermissionManager() noexcept {
    installDefaultMap();
}

RegionGeometry PermissionManager::geometry(RegionId region) const noexcept {
    if (region >= RegionId::Count) {
        return RegionGeometry{};
    }
    return segments_[regionIndex(region)].geometry;
}

PermissionMask PermissionManager::permissions(RegionId region,
                                              World world) const noexcept {
    if (region >= RegionId::Count || !validWorld(world)) {
        return kPermNone;
    }
    return segments_[regionIndex(region)].permissions[permissionIndex(world)];
}

std::optional<RegionId>
PermissionManager::regionAt(Address address) const noexcept {
    for (std::size_t index = 0; index < kRegionCount; ++index) {
        const Segment &segment = segments_[index];
        if (segment.geometry.configured && address >= segment.geometry.base &&
            static_cast<std::uint64_t>(address) < segment.geometry.end) {
            return static_cast<RegionId>(index);
        }
    }
    return std::nullopt;
}

PmsResult PermissionManager::configureIram0(Address base, std::size_t size,
                                            Address split0, Address split1) {
    if (locked_) {
        return reject(PmsFault::Locked, base, RegionId::Iram0Segment0);
    }

    std::uint64_t end = 0;
    if (!rangeFits(base, size, &end)) {
        return reject(PmsFault::InvalidConfiguration, base,
                      RegionId::Iram0Segment0);
    }
    const std::uint64_t split0_value = split0;
    const std::uint64_t split1_value = split1;
    if (split0_value < base || split1_value < split0_value ||
        split1_value >= end) {
        return reject(PmsFault::SplitOrderViolation, split1,
                      RegionId::Iram0Segment1);
    }

    for (std::size_t index = 0; index < kRegionCount; ++index) {
        const RegionId id = static_cast<RegionId>(index);
        if (id == RegionId::Iram0Segment0 ||
            id == RegionId::Iram0Segment1 ||
            id == RegionId::Iram0Segment2) {
            continue;
        }
        const Segment &other = segments_[index];
        if (intersects(other.geometry, base, end)) {
            return reject(PmsFault::InvalidConfiguration, other.geometry.base,
                          id);
        }
    }

    segments_[regionIndex(RegionId::Iram0Segment0)].geometry =
        RegionGeometry{base, split0_value, true};
    segments_[regionIndex(RegionId::Iram0Segment1)].geometry =
        RegionGeometry{split0, split1_value, true};
    segments_[regionIndex(RegionId::Iram0Segment2)].geometry =
        RegionGeometry{split1, end, true};
    iram0_split0_ = split0;
    iram0_split1_ = split1;
    last_fault_ = PmsFault::None;
    return PmsResult::success();
}

PmsResult PermissionManager::configureDram0(Address base, std::size_t size,
                                            Address split) {
    if (locked_) {
        return reject(PmsFault::Locked, base, RegionId::Dram0Segment0);
    }

    std::uint64_t end = 0;
    if (!rangeFits(base, size, &end)) {
        return reject(PmsFault::InvalidConfiguration, base,
                      RegionId::Dram0Segment0);
    }
    const std::uint64_t split_value = split;
    if (split_value < base || split_value >= end) {
        return reject(PmsFault::SplitOrderViolation, split,
                      RegionId::Dram0Segment0);
    }

    for (std::size_t index = 0; index < kRegionCount; ++index) {
        const RegionId id = static_cast<RegionId>(index);
        if (id == RegionId::Dram0Segment0 || id == RegionId::Dram0Segment1) {
            continue;
        }
        const Segment &other = segments_[index];
        if (intersects(other.geometry, base, end)) {
            return reject(PmsFault::InvalidConfiguration, other.geometry.base,
                          id);
        }
    }

    segments_[regionIndex(RegionId::Dram0Segment0)].geometry =
        RegionGeometry{base, split_value, true};
    segments_[regionIndex(RegionId::Dram0Segment1)].geometry =
        RegionGeometry{split, end, true};
    dram0_split_ = split;
    last_fault_ = PmsFault::None;
    return PmsResult::success();
}

PmsResult PermissionManager::configureFlash(Address base, std::size_t size) {
    if (locked_) {
        return reject(PmsFault::Locked, base, RegionId::Flash);
    }
    std::uint64_t end = 0;
    if (!rangeFits(base, size, &end)) {
        return reject(PmsFault::InvalidConfiguration, base, RegionId::Flash);
    }
    for (std::size_t index = 0; index < kRegionCount; ++index) {
        const RegionId id = static_cast<RegionId>(index);
        if (id == RegionId::Flash) {
            continue;
        }
        const Segment &other = segments_[index];
        if (intersects(other.geometry, base, end)) {
            return reject(PmsFault::InvalidConfiguration, other.geometry.base,
                          id);
        }
    }
    segments_[regionIndex(RegionId::Flash)].geometry =
        RegionGeometry{base, end, true};
    last_fault_ = PmsFault::None;
    return PmsResult::success();
}

PmsResult PermissionManager::configurePeripheral(Address base,
                                                 std::size_t size) {
    if (locked_) {
        return reject(PmsFault::Locked, base, RegionId::Peripheral);
    }
    std::uint64_t end = 0;
    if (!rangeFits(base, size, &end)) {
        return reject(PmsFault::InvalidConfiguration, base,
                      RegionId::Peripheral);
    }
    for (std::size_t index = 0; index < kRegionCount; ++index) {
        const RegionId id = static_cast<RegionId>(index);
        if (id == RegionId::Peripheral) {
            continue;
        }
        const Segment &other = segments_[index];
        if (intersects(other.geometry, base, end)) {
            return reject(PmsFault::InvalidConfiguration, other.geometry.base,
                          id);
        }
    }
    segments_[regionIndex(RegionId::Peripheral)].geometry =
        RegionGeometry{base, end, true};
    last_fault_ = PmsFault::None;
    return PmsResult::success();
}

PmsResult PermissionManager::setPermissions(RegionId region, World world,
                                             PermissionMask permission) {
    if (locked_) {
        return reject(PmsFault::Locked, 0, region);
    }
    if (region >= RegionId::Count) {
        return reject(PmsFault::InvalidRegion, 0, region);
    }
    if (!validWorld(world)) {
        return reject(PmsFault::InvalidAccess, 0, region);
    }
    if (!validPermission(permission)) {
        return reject(PmsFault::InvalidPermission, 0, region);
    }

    segments_[regionIndex(region)].permissions[permissionIndex(world)] =
        permission;
    last_fault_ = PmsFault::None;
    return PmsResult::success();
}

PmsResult PermissionManager::lockPms() {
    locked_ = true;
    last_fault_ = PmsFault::None;
    return PmsResult::success();
}

PmsResult PermissionManager::checkAccess(World world, Address address,
                                         std::size_t size, AccessType access,
                                         RegionMask allowed_sram_regions) {
    if (!validWorld(world) || access < AccessType::Read ||
        access > AccessType::Execute) {
        return reject(PmsFault::InvalidAccess, address);
    }
    if (size == 0) {
        return reject(PmsFault::InvalidAccess, address);
    }

    std::uint64_t end = 0;
    if (!rangeFits(address, size, &end)) {
        return reject(PmsFault::AddressOverflow, address);
    }

    const PermissionMask required = permissionForAccess(access);
    std::uint64_t cursor = address;
    RegionMask touched = 0;
    bool crossed_boundary = false;

    while (cursor < end) {
        std::optional<RegionId> found;
        for (std::size_t index = 0; index < kRegionCount; ++index) {
            const Segment &segment = segments_[index];
            if (segment.geometry.configured &&
                cursor >= segment.geometry.base &&
                cursor < segment.geometry.end) {
                found = static_cast<RegionId>(index);
                break;
            }
        }
        if (!found.has_value()) {
            return reject(PmsFault::Unmapped, static_cast<Address>(cursor),
                          kNoRegion, touched, crossed_boundary);
        }

        const RegionId region = *found;
        const Segment &segment = segments_[regionIndex(region)];
        const RegionMask bit = kRegionBit(region);
        touched = static_cast<RegionMask>(touched | bit);
        if (end > segment.geometry.end) {
            crossed_boundary = true;
        }

        if ((segment.permissions[permissionIndex(world)] & required) == 0) {
            return reject(PmsFault::PermissionDenied,
                          static_cast<Address>(cursor), region, touched,
                          crossed_boundary);
        }
        if (isSramRegion(region) && (allowed_sram_regions & bit) == 0) {
            return reject(PmsFault::RegionMaskDenied,
                          static_cast<Address>(cursor), region, touched,
                          crossed_boundary);
        }

        const std::uint64_t piece_end =
            std::min(end, segment.geometry.end);
        if (piece_end <= cursor) {
            return reject(PmsFault::InvalidConfiguration,
                          static_cast<Address>(cursor), region, touched,
                          crossed_boundary);
        }
        cursor = piece_end;
    }

    last_fault_ = PmsFault::None;
    return PmsResult::success(touched, crossed_boundary);
}

void PermissionManager::coldReset() noexcept {
    locked_ = false;
    last_fault_ = PmsFault::None;
    installDefaultMap();
}

void PermissionManager::installDefaultMap() noexcept {
    for (Segment &segment : segments_) {
        segment = Segment{};
    }

    segments_[regionIndex(RegionId::Iram0Segment0)].geometry =
        RegionGeometry{0x40000000U, 0x40040000U, true};
    segments_[regionIndex(RegionId::Iram0Segment1)].geometry =
        RegionGeometry{0x40040000U, 0x40060000U, true};
    segments_[regionIndex(RegionId::Iram0Segment2)].geometry =
        RegionGeometry{0x40060000U, 0x40080000U, true};
    segments_[regionIndex(RegionId::Dram0Segment0)].geometry =
        RegionGeometry{0x3FC80000U, 0x3FCA0000U, true};
    segments_[regionIndex(RegionId::Dram0Segment1)].geometry =
        RegionGeometry{0x3FCA0000U, 0x3FCC0000U, true};
    segments_[regionIndex(RegionId::Flash)].geometry =
        RegionGeometry{0x42000000U, 0x43000000U, true};
    segments_[regionIndex(RegionId::Peripheral)].geometry =
        RegionGeometry{0x60000000U, 0x70000000U, true};

    iram0_split0_ = 0x40040000U;
    iram0_split1_ = 0x40060000U;
    dram0_split_ = 0x3FCA0000U;

    for (std::size_t index = 0; index < kRegionCount; ++index) {
        segments_[index].permissions[permissionIndex(World::World0)] =
            kPermAll;
        segments_[index].permissions[permissionIndex(World::World1)] =
            kPermNone;
    }
}

PmsResult PermissionManager::reject(PmsFault fault, Address address,
                                    RegionId region, RegionMask touched,
                                    bool crossed) noexcept {
    last_fault_ = fault;
    return PmsResult{false, fault, address, region, touched, crossed};
}

bool PermissionManager::validWorld(World world) noexcept {
    return world == World::World0 || world == World::World1;
}

bool PermissionManager::validPermission(PermissionMask permission) noexcept {
    return (permission &
            static_cast<PermissionMask>(~kAllPermissionBits)) == 0;
}

bool PermissionManager::rangeFits(Address base, std::size_t size,
                                  std::uint64_t *end) noexcept {
    if (size == 0) {
        return false;
    }
    const std::uint64_t base_value = base;
    if (size > kAddressSpaceEnd - base_value) {
        return false;
    }
    *end = base_value + static_cast<std::uint64_t>(size);
    return true;
}

std::size_t PermissionManager::permissionIndex(World world) noexcept {
    return world == World::World0 ? 0U : 1U;
}

} // namespace esp_security

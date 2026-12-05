#pragma once

#include <cstdint>

namespace esp_security {

using Address = std::uint32_t;
using RegionMask = std::uint8_t;

enum class World : std::uint8_t {
    World0 = 0,
    World1 = 1,
};

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

using PermissionMask = std::uint8_t;

inline constexpr PermissionMask kPermNone = 0x00U;
inline constexpr PermissionMask kPermRead = 0x01U;
inline constexpr PermissionMask kPermWrite = 0x02U;
inline constexpr PermissionMask kPermExecute = 0x04U;
inline constexpr PermissionMask kPermReadWrite = kPermRead | kPermWrite;
inline constexpr PermissionMask kPermAll = kPermRead | kPermWrite | kPermExecute;

inline constexpr PermissionMask kAllPermissionBits = kPermAll;

enum class RegionId : std::uint8_t {
    Iram0Segment0 = 0,
    Iram0Segment1 = 1,
    Iram0Segment2 = 2,
    Dram0Segment0 = 3,
    Dram0Segment1 = 4,
    Flash = 5,
    Peripheral = 6,
    Count = 7,
};

inline constexpr std::uint8_t kRegionCount =
    static_cast<std::uint8_t>(RegionId::Count);

inline constexpr RegionMask kRegionBit(RegionId region) noexcept {
    const auto index = static_cast<std::uint8_t>(region);
    return index < kRegionCount
               ? static_cast<RegionMask>(RegionMask{1} << index)
               : RegionMask{0};
}

inline constexpr RegionMask kIram0Segment0Mask = kRegionBit(RegionId::Iram0Segment0);
inline constexpr RegionMask kIram0Segment1Mask = kRegionBit(RegionId::Iram0Segment1);
inline constexpr RegionMask kIram0Segment2Mask = kRegionBit(RegionId::Iram0Segment2);
inline constexpr RegionMask kDram0Segment0Mask = kRegionBit(RegionId::Dram0Segment0);
inline constexpr RegionMask kDram0Segment1Mask = kRegionBit(RegionId::Dram0Segment1);
inline constexpr RegionMask kFlashMask = kRegionBit(RegionId::Flash);
inline constexpr RegionMask kPeripheralMask = kRegionBit(RegionId::Peripheral);

inline constexpr RegionMask kSramRegionMask =
    kIram0Segment0Mask | kIram0Segment1Mask | kIram0Segment2Mask |
    kDram0Segment0Mask | kDram0Segment1Mask;

inline constexpr RegionMask kAllRegionMask =
    kSramRegionMask | kFlashMask | kPeripheralMask;

inline constexpr bool isSramRegion(RegionId region) noexcept {
    return region == RegionId::Iram0Segment0 ||
           region == RegionId::Iram0Segment1 ||
           region == RegionId::Iram0Segment2 ||
           region == RegionId::Dram0Segment0 ||
           region == RegionId::Dram0Segment1;
}

inline constexpr PermissionMask permissionForAccess(AccessType access) noexcept {
    switch (access) {
    case AccessType::Read:
        return kPermRead;
    case AccessType::Write:
        return kPermWrite;
    case AccessType::Execute:
        return kPermExecute;
    default:
        return kPermNone;
    }
}

} // namespace esp_security

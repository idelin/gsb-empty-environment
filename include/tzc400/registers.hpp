#pragma once

#include <array>
#include <cstdint>

namespace tzc400 {

// TZC-400 supports exactly 9 region filters (region 0 plus regions 1..8),
// up to 4 physical filter units and 16 NSAID master identifiers.
inline constexpr uint32_t kRegionCount = 9u;
inline constexpr uint32_t kMaxFilters = 4u;
inline constexpr uint32_t kNsaidCount = 16u;

// 4 KiB programming granule of the TZC-400.
inline constexpr uint64_t kPageSize = 4096u;
inline constexpr uint64_t kPageMask = 0x0FFFull;

// A region that uses subregion disable is split into 8 equal subregions.
inline constexpr uint32_t kSubregionCount = 8u;
inline constexpr uint64_t kMinSubregionRegionSize =
    static_cast<uint64_t>(kSubregionCount) * kPageSize; // 32 KiB

// BUILD_CONFIG register bit assignments (see ARM TZC-400 TRM).
inline constexpr uint32_t kBuildConfigGateKeeperPresentBit = 0x1u;
inline constexpr uint32_t kBuildConfigSpeculationPresentBit = 0x2u;
inline constexpr uint32_t kBuildConfigAddressWidthShift = 8u;
inline constexpr uint32_t kBuildConfigAddressWidthMask = 0x3Fu;
inline constexpr uint32_t kBuildConfigFilterShift = 24u;
inline constexpr uint32_t kBuildConfigFilterMask = 0xFu;

// GATE_KEEPER register: one open bit per filter for read and write paths.
inline constexpr uint32_t kGateOpenReadShift = 0u;
inline constexpr uint32_t kGateOpenWriteShift = 16u;
inline constexpr uint32_t kGateMask = 0xFu;

// REGION_ATTRIBUTES register bit assignments.
inline constexpr uint32_t kAttrFilterEnableShift = 0u;  // bits [3:0]
inline constexpr uint32_t kAttrFilterEnableMask = 0xFu;
inline constexpr uint32_t kAttrSubregionDisableShift = 8u; // bits [15:8]
inline constexpr uint32_t kAttrSubregionDisableMask = 0xFFu;
inline constexpr uint32_t kAttrSecureReadEnableBit = 0x40000000u;  // bit 30
inline constexpr uint32_t kAttrSecureWriteEnableBit = 0x80000000u; // bit 31

// REGION_ID_ACCESS register: two 16-bit NSAID permission matrices.
inline constexpr uint32_t kIdAccessNsaidReadShift = 0u;
inline constexpr uint32_t kIdAccessNsaidWriteShift = 16u;
inline constexpr uint32_t kIdAccessNsaidMask = 0xFFFFu;

// Raw 32-bit register view of one region (64-bit addresses are a pair).
struct RawRegionRegisters {
    uint32_t base_low = 0u;
    uint32_t base_high = 0u;
    uint32_t top_low = 0u;
    uint32_t top_high = 0u;
    uint32_t attributes = 0u;
    uint32_t id_access = 0u;
};

// Complete TZC-400 register snapshot as captured by the boot firmware.
struct RegisterSnapshot {
    uint32_t build_config = 0u;
    uint32_t gate_keeper = 0u;
    uint32_t speculation_ctrl = 0u;
    std::array<RawRegionRegisters, kRegionCount> regions{};
};

} // namespace tzc400

// Shared builders for the ARC MPU / SecureShield unit tests.
#ifndef ARC_SECURE_SHIELD_TEST_HELPERS_HPP
#define ARC_SECURE_SHIELD_TEST_HELPERS_HPP

#include "arc/secure_shield.hpp"

#include <cstdint>

namespace arc_test_helpers {

using namespace arc::secure_shield;

// Build an MPU_RDBn word: attempted base address plus the E enable bit.
inline std::uint32_t rdb(std::uint32_t base, bool enabled = true) {
    return (base & reg::RDB_BASE_MASK) | (enabled ? reg::RDB_ENABLE : 0u);
}

// Build an MPU_RDPn word from a size in bytes (must be legal), permissions
// and the S secure attribute.
inline std::uint32_t rdp(std::uint64_t size_bytes, const PermissionBits& perms,
                        bool secure = false) {
    const auto code = encodeSizeCode(size_bytes);
    std::uint32_t word = code.value_or(0) & reg::RDP_SIZE_CODE_MASK;
    word |= perms.toRdpBits();
    if (secure) word |= reg::RDP_SECURE;
    return word;
}

// Build an MPU_EN word from the enable flag and background permissions.
inline std::uint32_t mpuEn(bool enabled, const PermissionBits& background) {
    return (enabled ? reg::MPU_EN_ENABLE : 0u) | background.toMpuEnBits();
}

inline Region makeRegion(std::uint32_t index, std::uint32_t base,
                         std::uint64_t size_bytes, bool enabled, bool secure,
                         const PermissionBits& perms) {
    Region region;
    region.index = index;
    region.base = base;
    region.size_bytes = size_bytes;
    region.enabled = enabled;
    region.secure = secure;
    region.perm = perms;
    return region;
}

// Canonical SecureShield layout: normal user code, secure kernel code and
// secure kernel data, plus a user-read-only background.
inline ConfigReport crossDomainReport() {
    std::vector<Region> regions = {
        makeRegion(0, 0x00000000u, 0x100000ull, true, false,
                   PermissionBits{false, false, false, true, false, true}),
        makeRegion(1, 0x10000000u, 0x10000ull, true, true,
                   PermissionBits{true, false, true, false, false, false}),
        makeRegion(2, 0x20000000u, 0x1000ull, true, true,
                   PermissionBits{true, true, false, false, false, false}),
    };
    return buildConfiguration(
        regions, PermissionBits{false, false, false, true, false, false},
        true, SecureStat{});
}

} // namespace arc_test_helpers

#endif // ARC_SECURE_SHIELD_TEST_HELPERS_HPP

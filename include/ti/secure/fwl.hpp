#pragma once

#include "ti/secure/error.hpp"
#include "ti/secure/result.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ti::secure::fwl {

inline constexpr std::size_t kMaxRegions = 16;
inline constexpr std::size_t kMaxForegroundRegions = kMaxRegions - 1;
inline constexpr std::uint8_t kWildcardPrivId = 0xC3;
inline constexpr std::uint64_t kPageSize = 4096;
inline constexpr std::uint64_t kAddressSpaceSize = 1ULL << 48;

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Cache = 2,
    Debug = 3,
};

enum class Decision : std::uint8_t {
    Deny = 0,
    Allow = 1,
};

// Bit layout of a permission slot's 16-bit mask:
//   [ 0.. 3] non-secure user       R W C D
//   [ 4.. 7] non-secure supervisor R W C D
//   [ 8..11] secure user           R W C D
//   [12..15] secure supervisor     R W C D
constexpr std::uint16_t permission_bit(bool secure, bool supervisor, AccessType access) {
    return static_cast<std::uint16_t>(
        1u << ((secure ? 8u : 0u) + (supervisor ? 4u : 0u) +
               static_cast<std::uint32_t>(access)));
}

struct PermissionSlot {
    std::uint8_t priv_id = 0;
    std::uint16_t permissions = 0;
};

struct RegionConfig {
    std::uint64_t start_address = 0;
    std::uint64_t end_address = 0;
    std::uint8_t owner_priv_id = 0;
    std::array<PermissionSlot, 3> slots{};
};

struct RegionUpdate {
    std::uint64_t start_address = 0;
    std::uint64_t end_address = 0;
    std::array<PermissionSlot, 3> slots{};
};

struct Region {
    std::uint64_t start_address = 0;
    std::uint64_t end_address = 0;
    bool is_background = false;
    std::uint8_t owner_priv_id = 0;
    bool locked = false;
    std::array<PermissionSlot, 3> slots{};
};

struct AccessRequest {
    std::uint64_t address = 0;
    std::uint8_t priv_id = 0;
    bool secure = false;
    bool supervisor = false;
    AccessType access = AccessType::Read;
};

struct AccessResult {
    Decision decision = Decision::Deny;
    std::uint16_t effective_permissions = 0;
    std::size_t matched_regions = 0;
    std::size_t selected_region = 0;
};

class Firewall {
public:
    Firewall();

    bool configure_background(
        const RegionConfig& config,
        std::uint8_t caller_priv_id,
        Error& error);

    Result<std::size_t> add_foreground(
        const RegionConfig& config,
        std::uint8_t caller_priv_id);

    bool modify_region(
        std::size_t index,
        const RegionUpdate& update,
        std::uint8_t caller_priv_id,
        Error& error);

    bool lock_region(
        std::size_t index,
        std::uint8_t caller_priv_id,
        Error& error);

    Result<AccessResult> check_access(const AccessRequest& request) const;

    [[nodiscard]] std::size_t region_count() const noexcept { return region_count_; }
    [[nodiscard]] const Region* region(std::size_t index) const noexcept;

private:
    bool validate_region(
        const RegionConfig& config,
        bool background,
        Error& error) const;
    static std::uint16_t slot_permissions(const Region& region, std::uint8_t priv_id);

    std::array<Region, kMaxRegions> regions_{};
    std::size_t region_count_ = 0;
};

}  // namespace ti::secure::fwl

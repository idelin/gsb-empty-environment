#include "ti/secure/fwl.hpp"

#include <array>

namespace ti::secure::fwl {
namespace {

bool contains(const Region& region, std::uint64_t address) {
    return address >= region.start_address && address < region.end_address;
}

bool fail(Error& error, ErrorCode code, const char* message) {
    error = make_error(code, message);
    return false;
}

}  // namespace

Firewall::Firewall() {
    Region background;
    background.start_address = 0;
    background.end_address = kAddressSpaceSize;
    background.is_background = true;
    background.owner_priv_id = 0;
    background.locked = false;
    regions_[0] = background;
    region_count_ = 1;
}

bool Firewall::validate_region(
    const RegionConfig& config,
    bool background,
    Error& error) const {
    (void)background;
    if (config.owner_priv_id == kWildcardPrivId) {
        return fail(error, ErrorCode::FwlInvalidRegion,
                    "wildcard privilege ID cannot own a region");
    }
    if (config.start_address >= config.end_address) {
        return fail(error, ErrorCode::FwlInvalidRegion,
                    "region start must be below end");
    }
    if (config.start_address >= kAddressSpaceSize ||
        config.end_address > kAddressSpaceSize) {
        return fail(error, ErrorCode::FwlAddressOutOfRange,
                    "region exceeds the 48-bit address space");
    }
    if ((config.start_address % kPageSize) != 0 ||
        (config.end_address % kPageSize) != 0) {
        return fail(error, ErrorCode::FwlMisalignedAddress,
                    "region boundaries must be 4KB aligned");
    }
    return true;
}

bool Firewall::configure_background(
    const RegionConfig& config,
    std::uint8_t caller_priv_id,
    Error& error) {
    const Region& current = regions_[0];
    if (current.locked) {
        return fail(error, ErrorCode::FwlRegionLocked,
                    "background region is locked");
    }
    if (!validate_region(config, true, error)) {
        return false;
    }
    if (caller_priv_id == kWildcardPrivId ||
        caller_priv_id != current.owner_priv_id ||
        config.owner_priv_id != current.owner_priv_id) {
        return fail(error, ErrorCode::FwlNotOwner,
                    "only the background owner may modify it");
    }

    Region updated;
    updated.start_address = config.start_address;
    updated.end_address = config.end_address;
    updated.is_background = true;
    updated.owner_priv_id = current.owner_priv_id;
    updated.locked = current.locked;
    updated.slots = config.slots;
    regions_[0] = updated;
    return true;
}

Result<std::size_t> Firewall::add_foreground(
    const RegionConfig& config,
    std::uint8_t caller_priv_id) {
    if (region_count_ >= kMaxRegions) {
        return make_error(ErrorCode::FwlRegionLimit,
                          "firewall already contains 16 regions");
    }

    Error error;
    if (!validate_region(config, false, error)) {
        return error;
    }
    if (caller_priv_id == kWildcardPrivId ||
        caller_priv_id != config.owner_priv_id) {
        return make_error(ErrorCode::FwlNotOwner,
                          "caller must be the configured region owner");
    }

    Region region;
    region.start_address = config.start_address;
    region.end_address = config.end_address;
    region.is_background = false;
    region.owner_priv_id = config.owner_priv_id;
    region.locked = false;
    region.slots = config.slots;

    const std::size_t index = region_count_++;
    regions_[index] = region;
    return index;
}

bool Firewall::modify_region(
    std::size_t index,
    const RegionUpdate& update,
    std::uint8_t caller_priv_id,
    Error& error) {
    if (index >= region_count_) {
        return fail(error, ErrorCode::FwlIndexOutOfRange,
                    "region index is out of range");
    }
    Region& region = regions_[index];
    if (region.locked) {
        return fail(error, ErrorCode::FwlRegionLocked,
                    "region is locked");
    }
    if (caller_priv_id == kWildcardPrivId ||
        caller_priv_id != region.owner_priv_id) {
        return fail(error, ErrorCode::FwlNotOwner,
                    "only the region owner may modify it");
    }

    RegionConfig config;
    config.start_address = update.start_address;
    config.end_address = update.end_address;
    config.owner_priv_id = region.owner_priv_id;
    config.slots = update.slots;
    if (!validate_region(config, region.is_background, error)) {
        return false;
    }

    region.start_address = update.start_address;
    region.end_address = update.end_address;
    region.slots = update.slots;
    return true;
}

bool Firewall::lock_region(
    std::size_t index,
    std::uint8_t caller_priv_id,
    Error& error) {
    if (index >= region_count_) {
        return fail(error, ErrorCode::FwlIndexOutOfRange,
                    "region index is out of range");
    }
    Region& region = regions_[index];
    if (region.locked) {
        return fail(error, ErrorCode::FwlRegionLocked,
                    "region is already locked");
    }
    if (caller_priv_id == kWildcardPrivId ||
        caller_priv_id != region.owner_priv_id) {
        return fail(error, ErrorCode::FwlNotOwner,
                    "only the region owner may lock it");
    }
    region.locked = true;
    return true;
}

std::uint16_t Firewall::slot_permissions(
    const Region& region,
    std::uint8_t priv_id) {
    std::uint16_t exact = 0;
    bool any_exact = false;
    for (const PermissionSlot& slot : region.slots) {
        if (slot.priv_id == kWildcardPrivId || slot.priv_id != priv_id) {
            continue;
        }
        if (!any_exact) {
            exact = slot.permissions;
            any_exact = true;
        } else {
            exact = static_cast<std::uint16_t>(exact & slot.permissions);
        }
    }
    if (any_exact) {
        return exact;
    }

    std::uint16_t wildcard = 0;
    bool any_wildcard = false;
    for (const PermissionSlot& slot : region.slots) {
        if (slot.priv_id != kWildcardPrivId) {
            continue;
        }
        if (!any_wildcard) {
            wildcard = slot.permissions;
            any_wildcard = true;
        } else {
            wildcard = static_cast<std::uint16_t>(wildcard & slot.permissions);
        }
    }
    return any_wildcard ? wildcard : 0;
}

Result<AccessResult> Firewall::check_access(const AccessRequest& request) const {
    if (request.address >= kAddressSpaceSize) {
        return make_error(ErrorCode::FwlAddressOutOfRange,
                          "access address exceeds 48 bits");
    }
    if (request.priv_id == kWildcardPrivId) {
        return make_error(ErrorCode::FwlInvalidRequest,
                          "wildcard privilege ID is not a requester");
    }
    if (static_cast<std::uint32_t>(request.access) > 3u) {
        return make_error(ErrorCode::FwlInvalidRequest,
                          "invalid access type");
    }

    AccessResult result;
    bool any_foreground = false;
    std::uint16_t foreground_permissions = 0xFFFFu;
    for (std::size_t i = 1; i < region_count_; ++i) {
        const Region& region = regions_[i];
        if (!contains(region, request.address)) {
            continue;
        }
        const std::uint16_t permissions =
            slot_permissions(region, request.priv_id);
        if (!any_foreground) {
            foreground_permissions = permissions;
            result.selected_region = i;
            any_foreground = true;
        } else {
            foreground_permissions = static_cast<std::uint16_t>(
                foreground_permissions & permissions);
        }
        ++result.matched_regions;
    }

    if (!any_foreground) {
        const Region& background = regions_[0];
        if (contains(background, request.address)) {
            foreground_permissions = slot_permissions(background, request.priv_id);
            result.selected_region = 0;
            result.matched_regions = 1;
        } else {
            result.decision = Decision::Deny;
            result.effective_permissions = 0;
            return result;
        }
    }

    const std::uint16_t required_bit =
        permission_bit(request.secure, request.supervisor, request.access);
    result.effective_permissions = foreground_permissions;
    result.decision = (foreground_permissions & required_bit) != 0
                          ? Decision::Allow
                          : Decision::Deny;
    return result;
}

const Region* Firewall::region(std::size_t index) const noexcept {
    if (index >= region_count_) {
        return nullptr;
    }
    return &regions_[index];
}

}  // namespace ti::secure::fwl

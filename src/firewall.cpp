#include "cbass/firewall.hpp"

#include <algorithm>
#include <limits>

namespace cbass {
namespace {

constexpr std::uint64_t kPageMask = ~(kPageSize - 1U);

std::uint32_t read_u32_le(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8U) |
           (static_cast<std::uint32_t>(bytes[2]) << 16U) |
           (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

void write_u32_le(std::uint8_t* bytes, std::uint32_t value) noexcept {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

bool is_enabled_foreground(const RegionConfig& region) noexcept {
    return region.control.enable && !region.control.background;
}

bool is_enabled_background(const RegionConfig& region) noexcept {
    return region.control.enable && region.control.background;
}

bool ranges_overlap(const RegionConfig& lhs,
                    const RegionConfig& rhs) noexcept {
    return lhs.start_address <= rhs.end_address &&
           rhs.start_address <= lhs.end_address;
}

bool has_required_bits(std::uint16_t permission_mask,
                       std::uint16_t required) noexcept {
    return (permission_mask & required) == required;
}

}  // namespace

Control control_from_word(std::uint32_t word) {
    Control control;
    control.enable = (word & ControlEnable) != 0;
    control.lock = (word & ControlLock) != 0;
    control.background = (word & ControlBackground) != 0;
    control.cacheable = (word & ControlCacheable) != 0;
    control.report_secure_violation = (word & ControlReportSecure) != 0;
    control.report_nonsecure_violation =
        (word & ControlReportNonsecure) != 0;
    control.report_privilege_violation =
        (word & ControlReportPrivilege) != 0;
    control.report_debug_violation = (word & ControlReportDebug) != 0;
    return control;
}

std::uint32_t control_to_word(const Control& control) {
    std::uint32_t word = 0;
    if (control.enable) {
        word |= ControlEnable;
    }
    if (control.lock) {
        word |= ControlLock;
    }
    if (control.background) {
        word |= ControlBackground;
    }
    if (control.cacheable) {
        word |= ControlCacheable;
    }
    if (control.report_secure_violation) {
        word |= ControlReportSecure;
    }
    if (control.report_nonsecure_violation) {
        word |= ControlReportNonsecure;
    }
    if (control.report_privilege_violation) {
        word |= ControlReportPrivilege;
    }
    if (control.report_debug_violation) {
        word |= ControlReportDebug;
    }
    return word;
}

PermissionSlot permission_from_word(std::uint32_t word) {
    PermissionSlot permission;
    permission.priv_id = static_cast<std::uint8_t>(word & 0xFFU);
    permission.mask = static_cast<std::uint16_t>((word >> 8U) & 0xFFFFU);
    permission.configured = true;
    return permission;
}

std::uint32_t permission_to_word(const PermissionSlot& permission) {
    return static_cast<std::uint32_t>(permission.priv_id) |
           (static_cast<std::uint32_t>(permission.mask) << 8U);
}

DecodeResult decode_region_slot_le(const std::uint8_t* bytes,
                                   std::size_t size) {
    DecodeResult result;
    if (bytes == nullptr || size < kRegionSlotByteCount) {
        result.error = DecodeError::ImageTooShort;
        return result;
    }

    const std::uint32_t control_word = read_u32_le(bytes + 0);
    const std::uint32_t start_low = read_u32_le(bytes + 4);
    const std::uint32_t start_high = read_u32_le(bytes + 8);
    const std::uint32_t end_low = read_u32_le(bytes + 12);
    const std::uint32_t end_high = read_u32_le(bytes + 16);

    result.region.control = control_from_word(control_word);
    result.region.start_address =
        static_cast<std::uint64_t>(start_low) |
        (static_cast<std::uint64_t>(start_high) << 32U);
    result.region.end_address =
        static_cast<std::uint64_t>(end_low) |
        (static_cast<std::uint64_t>(end_high) << 32U);
    for (std::size_t index = 0; index < kPermissionSlotCount; ++index) {
        result.region.permissions[index] =
            permission_from_word(read_u32_le(bytes + 20 + index * 4));
    }

    result.ok = true;
    result.error = DecodeError::None;
    return result;
}

std::array<std::uint8_t, kRegionSlotByteCount> encode_region_slot_le(
    const RegionConfig& region) {
    std::array<std::uint8_t, kRegionSlotByteCount> bytes{};

    write_u32_le(bytes.data() + 0, control_to_word(region.control));
    write_u32_le(bytes.data() + 4,
                 static_cast<std::uint32_t>(region.start_address));
    write_u32_le(bytes.data() + 8,
                 static_cast<std::uint32_t>(region.start_address >> 32U));
    write_u32_le(bytes.data() + 12,
                 static_cast<std::uint32_t>(region.end_address));
    write_u32_le(bytes.data() + 16,
                 static_cast<std::uint32_t>(region.end_address >> 32U));
    for (std::size_t index = 0; index < kPermissionSlotCount; ++index) {
        write_u32_le(bytes.data() + 20 + index * 4,
                     permission_to_word(region.permissions[index]));
    }
    return bytes;
}

std::uint16_t required_permission_mask(const AccessRequest& request) noexcept {
    std::uint16_t mask = 0;
    switch (request.operation) {
        case AccessOperation::Read:
            mask |= PermissionRead;
            break;
        case AccessOperation::Write:
            mask |= PermissionWrite;
            break;
        case AccessOperation::Execute:
            mask |= PermissionExecute;
            break;
    }
    mask |= request.is_secure ? PermissionSecure : PermissionNonsecure;
    mask |= request.is_privileged ? PermissionPrivileged : PermissionUser;
    mask |= request.is_debug ? PermissionDebug : PermissionData;
    return mask;
}

RegionValidation validate_region_config(const RegionConfig& region) {
    if ((region.start_address & (kPageSize - 1U)) != 0) {
        return {false, Reason::StartAddressUnaligned};
    }
    if ((region.end_address & (kPageSize - 1U)) != 0) {
        return {false, Reason::EndAddressUnaligned};
    }
    if (region.start_address > region.end_address) {
        return {false, Reason::StartAfterEnd};
    }
    return {true, Reason::None};
}

Firewall::Firewall(FirewallOptions options)
    : regions_(options.region_slots),
      owner_priv_id_(options.owner_priv_id) {}

Firewall::Firewall(std::size_t region_slots)
    : Firewall(FirewallOptions{region_slots, std::nullopt}) {}

Firewall::Firewall(std::size_t region_slots, std::uint8_t owner_priv_id)
    : Firewall(FirewallOptions{region_slots, owner_priv_id}) {}

std::size_t Firewall::slot_capacity() const noexcept {
    return regions_.size();
}

bool Firewall::is_channelized() const noexcept {
    return owner_priv_id_.has_value();
}

std::optional<std::uint8_t> Firewall::owner_priv_id() const noexcept {
    return owner_priv_id_;
}

std::optional<RegionConfig> Firewall::region(
    std::size_t slot_index) const noexcept {
    if (slot_index >= regions_.size() || !regions_[slot_index].present) {
        return std::nullopt;
    }
    return regions_[slot_index].region;
}

bool Firewall::is_authorized_writer(std::uint8_t writer_priv_id) const noexcept {
    return !owner_priv_id_.has_value() ||
           *owner_priv_id_ == writer_priv_id;
}

ConfigResult Firewall::reject_config(std::size_t slot_index,
                                     Reason reason,
                                     std::uint8_t writer_priv_id,
                                     ViolationType violation_type) {
    latch(violation_type, reason, writer_priv_id, 0, 0, slot_index);
    return {false, reason, slot_index};
}

bool Firewall::validate_against_peers(
    std::size_t replaced_slot, const RegionConfig& candidate,
    Reason& reason) const noexcept {
    std::size_t background_count = 0;

    for (std::size_t index = 0; index < regions_.size(); ++index) {
        const RegionConfig* region_ptr = nullptr;
        if (index == replaced_slot) {
            region_ptr = &candidate;
        } else if (regions_[index].present) {
            region_ptr = &regions_[index].region;
        }

        if (region_ptr != nullptr && is_enabled_background(*region_ptr)) {
            ++background_count;
            if (background_count > 1) {
                reason = Reason::BackgroundConflict;
                return false;
            }
        }
    }

    for (std::size_t lhs = 0; lhs < regions_.size(); ++lhs) {
        const RegionConfig* lhs_ptr = nullptr;
        if (lhs == replaced_slot) {
            lhs_ptr = &candidate;
        } else if (regions_[lhs].present) {
            lhs_ptr = &regions_[lhs].region;
        }
        if (lhs_ptr == nullptr || !is_enabled_foreground(*lhs_ptr)) {
            continue;
        }

        for (std::size_t rhs = lhs + 1; rhs < regions_.size(); ++rhs) {
            const RegionConfig* rhs_ptr = nullptr;
            if (rhs == replaced_slot) {
                rhs_ptr = &candidate;
            } else if (regions_[rhs].present) {
                rhs_ptr = &regions_[rhs].region;
            }
            if (rhs_ptr == nullptr || !is_enabled_foreground(*rhs_ptr)) {
                continue;
            }
            if (ranges_overlap(*lhs_ptr, *rhs_ptr)) {
                reason = Reason::ForegroundOverlap;
                return false;
            }
        }
    }

    reason = Reason::None;
    return true;
}

ConfigResult Firewall::commit_region(std::size_t slot_index,
                                     const RegionConfig& candidate,
                                     std::uint8_t writer_priv_id,
                                     ViolationType violation_type) {
    if (slot_index >= regions_.size()) {
        return reject_config(slot_index, Reason::InvalidSlot, writer_priv_id,
                             violation_type);
    }
    if (!is_authorized_writer(writer_priv_id)) {
        return reject_config(slot_index, Reason::NotOwner, writer_priv_id,
                             violation_type);
    }
    if (regions_[slot_index].present &&
        regions_[slot_index].region.control.lock) {
        return reject_config(slot_index, Reason::RegionLocked, writer_priv_id,
                             violation_type);
    }

    const RegionValidation validation = validate_region_config(candidate);
    if (!validation.valid) {
        return reject_config(slot_index, validation.reason, writer_priv_id,
                             violation_type);
    }

    Reason peer_reason = Reason::None;
    if (!validate_against_peers(slot_index, candidate, peer_reason)) {
        return reject_config(slot_index, peer_reason, writer_priv_id,
                             violation_type);
    }

    regions_[slot_index].present = true;
    regions_[slot_index].region = candidate;
    return {true, Reason::None, slot_index};
}

ConfigResult Firewall::write_region(std::size_t slot_index,
                                    const RegionConfig& region,
                                    std::uint8_t writer_priv_id) {
    return commit_region(slot_index, region, writer_priv_id,
                         ViolationType::ConfigurationWrite);
}

ConfigResult Firewall::write_control(std::size_t slot_index,
                                     const Control& control,
                                     std::uint8_t writer_priv_id) {
    if (slot_index >= regions_.size() || !regions_[slot_index].present) {
        return reject_config(slot_index, Reason::InvalidSlot, writer_priv_id,
                             ViolationType::ConfigurationWrite);
    }
    RegionConfig candidate = regions_[slot_index].region;
    candidate.control = control;
    return commit_region(slot_index, candidate, writer_priv_id,
                         ViolationType::ConfigurationWrite);
}

ConfigResult Firewall::write_range(std::size_t slot_index,
                                   std::uint64_t start_address,
                                   std::uint64_t end_address,
                                   std::uint8_t writer_priv_id) {
    if (slot_index >= regions_.size() || !regions_[slot_index].present) {
        return reject_config(slot_index, Reason::InvalidSlot, writer_priv_id,
                             ViolationType::ConfigurationWrite);
    }
    RegionConfig candidate = regions_[slot_index].region;
    candidate.start_address = start_address;
    candidate.end_address = end_address;
    return commit_region(slot_index, candidate, writer_priv_id,
                         ViolationType::ConfigurationWrite);
}

ConfigResult Firewall::write_permission(std::size_t slot_index,
                                        std::size_t permission_index,
                                        const PermissionSlot& permission,
                                        std::uint8_t writer_priv_id) {
    if (slot_index >= regions_.size() || !regions_[slot_index].present) {
        return reject_config(slot_index, Reason::InvalidSlot, writer_priv_id,
                             ViolationType::ConfigurationWrite);
    }
    if (permission_index >= kPermissionSlotCount) {
        return reject_config(slot_index, Reason::InvalidPermissionSlot,
                             writer_priv_id,
                             ViolationType::ConfigurationWrite);
    }
    RegionConfig candidate = regions_[slot_index].region;
    candidate.permissions[permission_index] = permission;
    return commit_region(slot_index, candidate, writer_priv_id,
                         ViolationType::ConfigurationWrite);
}

ConfigResult Firewall::lock_region(std::size_t slot_index,
                                   std::uint8_t writer_priv_id) {
    if (slot_index >= regions_.size() || !regions_[slot_index].present) {
        return reject_config(slot_index, Reason::InvalidSlot, writer_priv_id,
                             ViolationType::ConfigurationWrite);
    }
    RegionConfig candidate = regions_[slot_index].region;
    candidate.control.lock = true;
    return commit_region(slot_index, candidate, writer_priv_id,
                         ViolationType::ConfigurationWrite);
}

const Firewall::RegionEntry* Firewall::foreground_for_page(
    std::uint64_t page) const noexcept {
    for (const RegionEntry& entry : regions_) {
        if (entry.present && is_enabled_foreground(entry.region) &&
            page >= entry.region.start_address &&
            page <= entry.region.end_address) {
            return &entry;
        }
    }
    return nullptr;
}

const Firewall::RegionEntry* Firewall::background_for_page(
    std::uint64_t page) const noexcept {
    for (const RegionEntry& entry : regions_) {
        if (entry.present && is_enabled_background(entry.region) &&
            page >= entry.region.start_address &&
            page <= entry.region.end_address) {
            return &entry;
        }
    }
    return nullptr;
}

std::optional<std::uint64_t> Firewall::next_foreground_start_after(
    std::uint64_t page) const noexcept {
    std::optional<std::uint64_t> next;
    for (const RegionEntry& entry : regions_) {
        if (!entry.present || !is_enabled_foreground(entry.region) ||
            entry.region.start_address <= page) {
            continue;
        }
        if (!next.has_value() || entry.region.start_address < *next) {
            next = entry.region.start_address;
        }
    }
    return next;
}

bool Firewall::permission_allows(const RegionEntry& entry,
                                 const AccessRequest& request) const noexcept {
    const std::uint16_t required = required_permission_mask(request);
    bool saw_exact_match = false;
    bool exact_allowed = true;

    for (const PermissionSlot& permission : entry.region.permissions) {
        if (!permission.configured) {
            continue;
        }
        if (permission.priv_id != kWildcardPrivId &&
            permission.priv_id == request.priv_id) {
            saw_exact_match = true;
            if (!has_required_bits(permission.mask, required)) {
                exact_allowed = false;
            }
        }
    }
    if (saw_exact_match) {
        return exact_allowed;
    }

    for (const PermissionSlot& permission : entry.region.permissions) {
        if (!permission.configured) {
            continue;
        }
        if (permission.priv_id == kWildcardPrivId &&
            has_required_bits(permission.mask, required)) {
            return true;
        }
    }
    return false;
}

AccessDecision Firewall::check_access(const AccessRequest& request) {
    AccessDecision decision;
    decision.reason = Reason::None;

    bool operation_valid = true;
    switch (request.operation) {
        case AccessOperation::Read:
        case AccessOperation::Write:
        case AccessOperation::Execute:
            break;
        default:
            operation_valid = false;
            break;
    }
    if (!operation_valid) {
        decision.reason = Reason::InvalidOperation;
        decision.fault_page = request.address & kPageMask;
        latch(ViolationType::BusAccess, decision.reason, request.priv_id,
              request.address, request.length);
        return decision;
    }

    if (request.length == 0) {
        decision.reason = Reason::InvalidLength;
        decision.fault_page = request.address & kPageMask;
        latch(ViolationType::BusAccess, decision.reason, request.priv_id,
              request.address, request.length);
        return decision;
    }

    if (request.length >
        std::numeric_limits<std::uint64_t>::max() - request.address) {
        decision.reason = Reason::AddressOverflow;
        decision.fault_page = request.address & kPageMask;
        latch(ViolationType::BusAccess, decision.reason, request.priv_id,
              request.address, request.length);
        return decision;
    }

    const std::uint64_t end_address = request.address + request.length;
    const std::uint64_t last_page = (end_address - 1U) & kPageMask;
    std::uint64_t page = request.address & kPageMask;

    while (true) {
        const RegionEntry* foreground = foreground_for_page(page);
        if (foreground != nullptr) {
            ++decision.segments_checked;
            if (!permission_allows(*foreground, request)) {
                decision.reason = Reason::PermissionDenied;
                decision.slot_index =
                    static_cast<std::size_t>(foreground - regions_.data());
                decision.fault_page = page;
                latch(ViolationType::BusAccess, decision.reason,
                      request.priv_id, request.address, request.length,
                      decision.slot_index);
                return decision;
            }

            const std::uint64_t foreground_last_page =
                std::min(foreground->region.end_address, last_page);
            if (foreground_last_page == last_page) {
                break;
            }
            page = foreground_last_page + kPageSize;
            continue;
        }

        const RegionEntry* background = background_for_page(page);
        if (background != nullptr) {
            ++decision.segments_checked;
            if (!permission_allows(*background, request)) {
                decision.reason = Reason::PermissionDenied;
                decision.slot_index =
                    static_cast<std::size_t>(background - regions_.data());
                decision.fault_page = page;
                latch(ViolationType::BusAccess, decision.reason,
                      request.priv_id, request.address, request.length,
                      decision.slot_index);
                return decision;
            }

            std::uint64_t background_last_page =
                std::min(background->region.end_address, last_page);
            const std::optional<std::uint64_t> next_foreground =
                next_foreground_start_after(page);
            if (next_foreground.has_value() &&
                *next_foreground <= background_last_page) {
                background_last_page = *next_foreground - kPageSize;
            }
            if (background_last_page == last_page) {
                break;
            }
            page = background_last_page + kPageSize;
            continue;
        }

        decision.reason = Reason::NoRegion;
        decision.fault_page = page;
        latch(ViolationType::BusAccess, decision.reason, request.priv_id,
              request.address, request.length);
        return decision;
    }

    decision.allowed = true;
    decision.reason = Reason::None;
    return decision;
}

bool Firewall::has_violation() const noexcept {
    return violation_.has_value();
}

std::optional<Violation> Firewall::last_violation() const noexcept {
    return violation_;
}

std::uint64_t Firewall::violation_count() const noexcept {
    return violation_count_;
}

ConfigResult Firewall::clear_violation(std::uint8_t writer_priv_id) {
    if (!is_authorized_writer(writer_priv_id)) {
        latch(ViolationType::ViolationClear, Reason::NotOwner,
              writer_priv_id);
        return {false, Reason::NotOwner, kNoSlot};
    }
    violation_.reset();
    return {true, Reason::None, kNoSlot};
}

void Firewall::latch(ViolationType type, Reason reason,
                     std::uint8_t requester_priv_id, std::uint64_t address,
                     std::uint64_t length,
                     std::size_t slot_index) noexcept {
    Violation violation;
    violation.type = type;
    violation.reason = reason;
    violation.requester_priv_id = requester_priv_id;
    violation.address = address;
    violation.length = length;
    violation.slot_index = slot_index;
    violation.sequence = ++violation_count_;
    violation_ = violation;
}

}  // namespace cbass

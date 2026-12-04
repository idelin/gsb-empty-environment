#include "xrdc/xrdc.hpp"

#include <limits>

namespace xrdc {

namespace {

bool access_masks_valid(const std::array<AccessMask, kMaxDomains>& permissions) noexcept {
    for (const AccessMask permission : permissions) {
        if ((permission & static_cast<AccessMask>(~kAccessAll)) != 0U) {
            return false;
        }
    }
    return true;
}

bool access_type_valid(AccessType access) noexcept {
    const AccessMask required = access_mask(access);
    return required != kAccessNone &&
           (required & static_cast<AccessMask>(~kAccessAll)) == 0U;
}

} // namespace

const char* status_message(StatusCode status) noexcept {
    switch (status) {
    case StatusCode::Ok:
        return "ok";
    case StatusCode::InvalidArgument:
        return "invalid argument";
    case StatusCode::InvalidAccessMask:
        return "invalid access mask";
    case StatusCode::InvalidAccessType:
        return "invalid access type";
    case StatusCode::DomainOutOfRange:
        return "domain out of range";
    case StatusCode::InvalidSecurityAttribute:
        return "invalid security attribute";
    case StatusCode::InvalidLockRegister:
        return "invalid lock register";
    case StatusCode::RangeOverflow:
        return "address range overflow";
    case StatusCode::EmptyRegion:
        return "empty memory region";
    case StatusCode::UnalignedRegion:
        return "unaligned memory region";
    case StatusCode::MasterNotFound:
        return "master not found";
    case StatusCode::RegionNotFound:
        return "region not found";
    case StatusCode::RegionAlreadyExists:
        return "region already exists";
    case StatusCode::PeripheralNotFound:
        return "peripheral not found";
    case StatusCode::PeripheralAlreadyExists:
        return "peripheral already exists";
    case StatusCode::PeripheralUnavailable:
        return "peripheral unavailable";
    case StatusCode::SecurityConfigurationLocked:
        return "security configuration locked";
    case StatusCode::IrreversibleLock:
        return "irreversible lock";
    case StatusCode::LockNotEnabled:
        return "global lock enable is required";
    case StatusCode::AddressUnmapped:
        return "address unmapped";
    case StatusCode::IncompleteMapping:
        return "access range is not fully mapped";
    case StatusCode::AccessDenied:
        return "access denied";
    case StatusCode::PeripheralAccessDenied:
        return "peripheral access denied";
    case StatusCode::SemaphoreBusy:
        return "semaphore owned by another domain";
    case StatusCode::SemaphoreNotOwned:
        return "semaphore not owned by domain";
    case StatusCode::SemaphoreDisabled:
        return "semaphore gating disabled";
    }
    return "unknown status";
}

MasterDomainAssignment decode_mda(std::uint32_t register_value) noexcept {
    MasterDomainAssignment assignment;
    assignment.did = static_cast<DomainId>(
        (register_value & mda_bits::kDidMask) >> mda_bits::kDidShift);
    assignment.privileged =
        (register_value & mda_bits::kPaMask) != 0U;
    assignment.security = static_cast<SecurityAttribute>(
        (register_value & mda_bits::kSaMask) >> mda_bits::kSaShift);
    return assignment;
}

std::uint32_t encode_mda(const MasterDomainAssignment& assignment) noexcept {
    const std::uint32_t did =
        static_cast<std::uint32_t>(assignment.did) << mda_bits::kDidShift;
    const std::uint32_t privilege =
        assignment.privileged ? mda_bits::kPaMask : 0U;
    const std::uint32_t security =
        (static_cast<std::uint32_t>(assignment.security) & 0x03U)
        << mda_bits::kSaShift;
    return (did & mda_bits::kDidMask) | privilege | security;
}

StatusCode validate_mda(const MasterDomainAssignment& assignment) noexcept {
    if (assignment.did >= kMaxDomains) {
        return StatusCode::DomainOutOfRange;
    }
    if (static_cast<std::uint8_t>(assignment.security) > 0x03U) {
        return StatusCode::InvalidSecurityAttribute;
    }
    return StatusCode::Ok;
}

StatusCode validate_region(const MemoryRegion& region) noexcept {
    if (!access_masks_valid(region.permissions)) {
        return StatusCode::InvalidAccessMask;
    }
    if (region.start >= region.end) {
        return StatusCode::EmptyRegion;
    }
    if ((region.start % kMemoryRegionAlignment) != 0U ||
        (region.end % kMemoryRegionAlignment) != 0U) {
        return StatusCode::UnalignedRegion;
    }
    return StatusCode::Ok;
}

StatusCode validate_pdac_slot(const PdacSlot& slot) noexcept {
    if (!access_masks_valid(slot.permissions)) {
        return StatusCode::InvalidAccessMask;
    }
    return StatusCode::Ok;
}

std::uint32_t LockStateBits::raw() const noexcept {
    std::uint32_t value = 0U;
    if (gvld) {
        value |= lock_bits::kGvldBit;
    }
    if (lk1) {
        value |= lock_bits::kLk1Bit;
    }
    if (lk2) {
        value |= lock_bits::kLk2Bit;
    }
    return value;
}

std::optional<LockStateBits> decode_lock_register(std::uint32_t register_value) noexcept {
    if ((register_value & ~lock_bits::kValidMask) != 0U) {
        return std::nullopt;
    }
    LockStateBits state;
    state.gvld = (register_value & lock_bits::kGvldBit) != 0U;
    state.lk1 = (register_value & lock_bits::kLk1Bit) != 0U;
    state.lk2 = (register_value & lock_bits::kLk2Bit) != 0U;
    return state;
}

bool LockStateMachine::configuration_writable() const noexcept {
    if (state_.lk2) {
        return false;
    }
    return !(state_.gvld && state_.lk1);
}

StatusCode LockStateMachine::write_register(std::uint32_t register_value) noexcept {
    const std::optional<LockStateBits> decoded = decode_lock_register(register_value);
    if (!decoded.has_value()) {
        return StatusCode::InvalidLockRegister;
    }
    return write(*decoded);
}

StatusCode LockStateMachine::write(const LockStateBits& desired) noexcept {
    if (state_.lk2) {
        if (desired == state_) {
            return StatusCode::Ok;
        }
        return StatusCode::IrreversibleLock;
    }
    if (desired.lk1 && !desired.gvld) {
        return StatusCode::LockNotEnabled;
    }
    if (desired.lk2 && !desired.gvld) {
        return StatusCode::LockNotEnabled;
    }
    state_ = desired;
    return StatusCode::Ok;
}

StatusCode LockStateMachine::set_gvld(bool enabled) noexcept {
    LockStateBits desired = state_;
    desired.gvld = enabled;
    return write(desired);
}

StatusCode LockStateMachine::raise_lk1() noexcept {
    LockStateBits desired = state_;
    desired.lk1 = true;
    return write(desired);
}

StatusCode LockStateMachine::clear_lk1() noexcept {
    LockStateBits desired = state_;
    desired.lk1 = false;
    return write(desired);
}

StatusCode LockStateMachine::raise_lk2() noexcept {
    LockStateBits desired = state_;
    desired.lk2 = true;
    return write(desired);
}

StatusCode XrdcController::configuration_write_status() const noexcept {
    if (locks_.state().lk2) {
        return StatusCode::IrreversibleLock;
    }
    if (!locks_.configuration_writable()) {
        return StatusCode::SecurityConfigurationLocked;
    }
    return StatusCode::Ok;
}

const MasterDomainAssignment* XrdcController::find_master(MasterId master) const {
    const auto iterator = masters_.find(master);
    if (iterator == masters_.end()) {
        return nullptr;
    }
    return &iterator->second;
}

const XrdcController::PeripheralState*
XrdcController::find_peripheral(PdacSlotId slot) const {
    const auto iterator = peripherals_.find(slot);
    if (iterator == peripherals_.end()) {
        return nullptr;
    }
    return &iterator->second;
}

StatusCode XrdcController::configure_master(
    MasterId master,
    const MasterDomainAssignment& assignment) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const StatusCode validation = validate_mda(assignment);
    if (!status_ok(validation)) {
        return validation;
    }
    masters_[master] = assignment;
    return StatusCode::Ok;
}

StatusCode XrdcController::write_mda_register(
    MasterId master,
    std::uint32_t register_value) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    return configure_master(master, decode_mda(register_value));
}

StatusCode XrdcController::remove_master(MasterId master) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const auto iterator = masters_.find(master);
    if (iterator == masters_.end()) {
        return StatusCode::MasterNotFound;
    }
    masters_.erase(iterator);
    return StatusCode::Ok;
}

std::optional<MasterDomainAssignment>
XrdcController::master_assignment(MasterId master) const {
    const MasterDomainAssignment* assignment = find_master(master);
    if (assignment == nullptr) {
        return std::nullopt;
    }
    return *assignment;
}

std::optional<std::uint32_t>
XrdcController::mda_register(MasterId master) const {
    const MasterDomainAssignment* assignment = find_master(master);
    if (assignment == nullptr) {
        return std::nullopt;
    }
    return encode_mda(*assignment);
}

StatusCode XrdcController::add_region(
    RegionId region_id,
    const MemoryRegion& descriptor) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const StatusCode validation = validate_region(descriptor);
    if (!status_ok(validation)) {
        return validation;
    }
    if (regions_.find(region_id) != regions_.end()) {
        return StatusCode::RegionAlreadyExists;
    }
    regions_[region_id] = descriptor;
    return StatusCode::Ok;
}

StatusCode XrdcController::update_region(
    RegionId region_id,
    const MemoryRegion& descriptor) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const StatusCode validation = validate_region(descriptor);
    if (!status_ok(validation)) {
        return validation;
    }
    const auto iterator = regions_.find(region_id);
    if (iterator == regions_.end()) {
        return StatusCode::RegionNotFound;
    }
    iterator->second = descriptor;
    return StatusCode::Ok;
}

StatusCode XrdcController::remove_region(RegionId region_id) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const auto iterator = regions_.find(region_id);
    if (iterator == regions_.end()) {
        return StatusCode::RegionNotFound;
    }
    regions_.erase(iterator);
    return StatusCode::Ok;
}

std::optional<MemoryRegion> XrdcController::region(RegionId region_id) const {
    const auto iterator = regions_.find(region_id);
    if (iterator == regions_.end()) {
        return std::nullopt;
    }
    return iterator->second;
}

std::size_t XrdcController::region_count() const noexcept {
    return regions_.size();
}

StatusCode XrdcController::add_peripheral(
    PdacSlotId slot_id,
    const PdacSlot& descriptor) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const StatusCode validation = validate_pdac_slot(descriptor);
    if (!status_ok(validation)) {
        return validation;
    }
    if (peripherals_.find(slot_id) != peripherals_.end()) {
        return StatusCode::PeripheralAlreadyExists;
    }
    PeripheralState state;
    state.descriptor = descriptor;
    peripherals_[slot_id] = state;
    return StatusCode::Ok;
}

StatusCode XrdcController::update_peripheral(
    PdacSlotId slot_id,
    const PdacSlot& descriptor) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const StatusCode validation = validate_pdac_slot(descriptor);
    if (!status_ok(validation)) {
        return validation;
    }
    const auto iterator = peripherals_.find(slot_id);
    if (iterator == peripherals_.end()) {
        return StatusCode::PeripheralNotFound;
    }
    iterator->second.descriptor = descriptor;
    iterator->second.semaphore_owner.reset();
    return StatusCode::Ok;
}

StatusCode XrdcController::remove_peripheral(PdacSlotId slot_id) {
    const StatusCode write_status = configuration_write_status();
    if (!status_ok(write_status)) {
        return write_status;
    }
    const auto iterator = peripherals_.find(slot_id);
    if (iterator == peripherals_.end()) {
        return StatusCode::PeripheralNotFound;
    }
    peripherals_.erase(iterator);
    return StatusCode::Ok;
}

std::optional<PdacSlot> XrdcController::peripheral(PdacSlotId slot_id) const {
    const PeripheralState* state = find_peripheral(slot_id);
    if (state == nullptr) {
        return std::nullopt;
    }
    return state->descriptor;
}

std::optional<DomainId>
XrdcController::semaphore_owner(PdacSlotId slot_id) const {
    const PeripheralState* state = find_peripheral(slot_id);
    if (state == nullptr) {
        return std::nullopt;
    }
    return state->semaphore_owner;
}

StatusCode XrdcController::write_lock_register(std::uint32_t register_value) {
    return locks_.write_register(register_value);
}

StatusCode XrdcController::set_gvld(bool enabled) {
    return locks_.set_gvld(enabled);
}

StatusCode XrdcController::raise_lk1() {
    return locks_.raise_lk1();
}

StatusCode XrdcController::clear_lk1() {
    return locks_.clear_lk1();
}

StatusCode XrdcController::raise_lk2() {
    return locks_.raise_lk2();
}

LockStateBits XrdcController::lock_state() const noexcept {
    return locks_.state();
}

AccessMask XrdcController::effective_permissions(
    DomainId domain,
    std::uint64_t address) const noexcept {
    if (domain >= kMaxDomains) {
        return kAccessNone;
    }
    AccessMask merged = kAccessNone;
    for (const auto& region_entry : regions_) {
        const MemoryRegion& descriptor = region_entry.second;
        if (!descriptor.valid) {
            continue;
        }
        if (address >= descriptor.start && address < descriptor.end) {
            merged |= descriptor.permissions_for(domain);
        }
    }
    return merged;
}

ArbitrationResult XrdcController::arbitrate_memory(
    MasterId master,
    std::uint64_t address,
    std::uint64_t size,
    AccessType access) const {
    const MasterDomainAssignment* assignment = find_master(master);
    if (assignment == nullptr) {
        return {StatusCode::MasterNotFound, kAccessNone};
    }
    if (!access_type_valid(access)) {
        return {StatusCode::InvalidAccessType, kAccessNone};
    }
    if (size == 0U) {
        return {StatusCode::InvalidArgument, kAccessNone};
    }
    if (address > std::numeric_limits<std::uint64_t>::max() - size) {
        return {StatusCode::RangeOverflow, kAccessNone};
    }

    const AccessMask required = access_mask(access);
    const std::uint64_t request_end = address + size;
    bool saw_mapping = false;
    bool saw_grant = false;
    AccessMask merged = kAccessNone;

    for (const auto& region_entry : regions_) {
        const MemoryRegion& descriptor = region_entry.second;
        if (!descriptor.valid) {
            continue;
        }
        if (descriptor.start >= request_end || descriptor.end <= address) {
            continue;
        }
        saw_mapping = true;
        const AccessMask permission = descriptor.permissions_for(assignment->did);
        merged |= permission;
        if ((permission & required) == required) {
            saw_grant = true;
        }
    }

    std::uint64_t covered_to = address;
    for (std::size_t round = 0U;
         round <= regions_.size() && covered_to < request_end;
         ++round) {
        bool progressed = false;
        for (const auto& region_entry : regions_) {
            const MemoryRegion& descriptor = region_entry.second;
            if (!descriptor.valid || descriptor.start > covered_to ||
                descriptor.end <= covered_to) {
                continue;
            }
            const AccessMask permission =
                descriptor.permissions_for(assignment->did);
            if ((permission & required) != required) {
                continue;
            }
            if (descriptor.end >= request_end) {
                covered_to = request_end;
            } else {
                covered_to = descriptor.end;
            }
            progressed = true;
        }
        if (!progressed) {
            break;
        }
    }

    if (!saw_mapping) {
        return {StatusCode::AddressUnmapped, kAccessNone};
    }
    if (!saw_grant) {
        return {StatusCode::AccessDenied, kAccessNone};
    }
    if (covered_to < request_end) {
        return {StatusCode::IncompleteMapping, kAccessNone};
    }
    return {StatusCode::Ok, merged};
}

ArbitrationResult XrdcController::arbitrate_peripheral(
    MasterId master,
    PdacSlotId slot_id,
    AccessType access) const {
    const MasterDomainAssignment* assignment = find_master(master);
    if (assignment == nullptr) {
        return {StatusCode::MasterNotFound, kAccessNone};
    }
    if (!access_type_valid(access)) {
        return {StatusCode::InvalidAccessType, kAccessNone};
    }
    const PeripheralState* state = find_peripheral(slot_id);
    if (state == nullptr) {
        return {StatusCode::PeripheralNotFound, kAccessNone};
    }
    if (!state->descriptor.valid) {
        return {StatusCode::PeripheralUnavailable, kAccessNone};
    }
    const AccessMask permission =
        state->descriptor.permissions_for(assignment->did);
    const AccessMask required = access_mask(access);
    if ((permission & required) != required) {
        return {StatusCode::PeripheralAccessDenied, kAccessNone};
    }
    if (state->descriptor.semaphore_required) {
        if (!state->semaphore_owner.has_value()) {
            return {StatusCode::SemaphoreNotOwned, kAccessNone};
        }
        if (*state->semaphore_owner != assignment->did) {
            return {StatusCode::SemaphoreBusy, kAccessNone};
        }
    }
    return {StatusCode::Ok, permission};
}

ArbitrationResult XrdcController::acquire_peripheral(
    MasterId master,
    PdacSlotId slot_id) {
    const MasterDomainAssignment* assignment = find_master(master);
    if (assignment == nullptr) {
        return {StatusCode::MasterNotFound, kAccessNone};
    }
    const auto iterator = peripherals_.find(slot_id);
    if (iterator == peripherals_.end()) {
        return {StatusCode::PeripheralNotFound, kAccessNone};
    }
    PeripheralState& state = iterator->second;
    if (!state.descriptor.valid) {
        return {StatusCode::PeripheralUnavailable, kAccessNone};
    }
    if (!state.descriptor.semaphore_required) {
        return {StatusCode::SemaphoreDisabled, kAccessNone};
    }
    const AccessMask permission =
        state.descriptor.permissions_for(assignment->did);
    if (permission == kAccessNone) {
        return {StatusCode::PeripheralAccessDenied, kAccessNone};
    }
    if (state.semaphore_owner.has_value()) {
        if (*state.semaphore_owner == assignment->did) {
            return {StatusCode::Ok, permission};
        }
        return {StatusCode::SemaphoreBusy, kAccessNone};
    }
    state.semaphore_owner = assignment->did;
    return {StatusCode::Ok, permission};
}

ArbitrationResult XrdcController::release_peripheral(
    MasterId master,
    PdacSlotId slot_id) {
    const MasterDomainAssignment* assignment = find_master(master);
    if (assignment == nullptr) {
        return {StatusCode::MasterNotFound, kAccessNone};
    }
    const auto iterator = peripherals_.find(slot_id);
    if (iterator == peripherals_.end()) {
        return {StatusCode::PeripheralNotFound, kAccessNone};
    }
    PeripheralState& state = iterator->second;
    if (!state.descriptor.valid) {
        return {StatusCode::PeripheralUnavailable, kAccessNone};
    }
    if (!state.descriptor.semaphore_required) {
        return {StatusCode::SemaphoreDisabled, kAccessNone};
    }
    if (!state.semaphore_owner.has_value() ||
        *state.semaphore_owner != assignment->did) {
        return {StatusCode::SemaphoreNotOwned, kAccessNone};
    }
    state.semaphore_owner.reset();
    return {StatusCode::Ok, kAccessNone};
}

} // namespace xrdc

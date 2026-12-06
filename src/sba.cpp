#include "pic32mz/sba.hpp"

#include <cstdint>

namespace pic32mz::sba {

std::string_view statusName(Status status) noexcept {
    switch (status) {
    case Status::Ok:
        return "ok";
    case Status::Denied:
        return "permission denied";
    case Status::InvalidTarget:
        return "invalid SBTx target";
    case Status::InvalidRegionIndex:
        return "invalid region index";
    case Status::InvalidGroup:
        return "invalid permission group";
    case Status::InvalidMask:
        return "permission mask uses reserved bits";
    case Status::InvalidSizeCode:
        return "invalid SIZE code";
    case Status::RegionAlignment:
        return "BASE is not naturally aligned to SIZE";
    case Status::AddressWrap:
        return "region or transaction crosses the 32-bit address wrap";
    case Status::RegionOverlap:
        return "enabled foreground regions overlap";
    case Status::CrossRegionBoundary:
        return "burst crosses a protection-region boundary";
    case Status::InvalidLength:
        return "invalid transaction length";
    case Status::Locked:
        return "configuration is locked until reset";
    case Status::InvalidRegister:
        return "invalid SBA register identifier";
    }
    return "unknown status";
}

uint32_t loadLittleEndian32(const uint8_t* data) noexcept {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

void storeLittleEndian32(uint8_t* data, uint32_t value) noexcept {
    data[0] = static_cast<uint8_t>(value & 0xFFu);
    data[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    data[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    data[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

RegionRegisterFields decodeRegionRegister(uint32_t word) noexcept {
    return RegionRegisterFields{
        word & kRegionBaseMask,
        static_cast<uint8_t>(word & kRegionSizeMask),
        (word & kRegionLockBit) != 0,
    };
}

uint32_t encodeRegionRegister(const RegionConfig& region) noexcept {
    return (region.base & kRegionBaseMask) |
           (static_cast<uint32_t>(region.size_code) & kRegionSizeMask) |
           (region.locked ? kRegionLockBit : 0u);
}

uint32_t encodePermissionRegister(uint8_t group_mask) noexcept {
    return static_cast<uint32_t>(group_mask & 0x0Fu);
}

namespace {

uint64_t regionEnd(const RegionConfig& region) noexcept {
    return static_cast<uint64_t>(region.base) + decodeSizeCode(region.size_code);
}

bool intervalsIntersect(uint64_t begin_a, uint64_t end_a,
                        uint64_t begin_b, uint64_t end_b) noexcept {
    return begin_a < end_b && begin_b < end_a;
}

Status validateRegionSet(const RegionSet& requested,
                         const RegionSet& current) noexcept {
    for (std::size_t index = 0; index < kRegionCount; ++index) {
        if (requested[index].read_groups > 0x0Fu ||
            requested[index].write_groups > 0x0Fu) {
            return Status::InvalidMask;
        }

        const RegionConfig& existing = current[index];
        const RegionConfig& candidate = requested[index];
        if (existing.locked &&
            (!candidate.locked ||
             candidate.base != existing.base ||
             candidate.size_code != existing.size_code ||
             candidate.read_groups != existing.read_groups ||
             candidate.write_groups != existing.write_groups)) {
            return Status::Locked;
        }
    }

    for (uint8_t first = 1; first < kRegionCount; ++first) {
        const RegionConfig& left = requested[first];
        if (left.size_code == 0) {
            continue;
        }
        if (left.size_code > kMaximumSizeCode) {
            return Status::InvalidSizeCode;
        }

        const uint32_t left_size = decodeSizeCode(left.size_code);
        if (left_size < kMinimumRegionBytes) {
            return Status::InvalidSizeCode;
        }
        if ((left.base & (left_size - 1u)) != 0) {
            return Status::RegionAlignment;
        }

        const uint64_t left_end = regionEnd(left);
        if (left_end > kU32MaxAddress) {
            return Status::AddressWrap;
        }

        for (uint8_t second = static_cast<uint8_t>(first + 1);
             second < kRegionCount; ++second) {
            const RegionConfig& right = requested[second];
            if (right.size_code == 0) {
                continue;
            }
            if (right.size_code > kMaximumSizeCode) {
                return Status::InvalidSizeCode;
            }

            const uint32_t right_size = decodeSizeCode(right.size_code);
            if ((right.base & (right_size - 1u)) != 0) {
                return Status::RegionAlignment;
            }
            const uint64_t right_end = regionEnd(right);
            if (right_end > kU32MaxAddress) {
                return Status::AddressWrap;
            }

            if (intervalsIntersect(static_cast<uint64_t>(left.base), left_end,
                                   static_cast<uint64_t>(right.base),
                                   right_end)) {
                return Status::RegionOverlap;
            }
        }
    }

    return Status::Ok;
}

std::size_t registerWordOffset(RegisterId register_id) noexcept {
    return static_cast<std::size_t>(register_id) * sizeof(uint32_t);
}

FaultCode faultCodeForStatus(Status status) noexcept {
    switch (status) {
    case Status::CrossRegionBoundary:
        return FaultCode::CrossRegionBoundary;
    case Status::AddressWrap:
        return FaultCode::AddressWrap;
    case Status::InvalidLength:
        return FaultCode::InvalidLength;
    case Status::Denied:
    default:
        return FaultCode::PermissionDenied;
    }
}

}  // namespace

CfgPg::CfgPg() noexcept = default;

Group CfgPg::groupFor(InitiatorId initiator_id) const noexcept {
    return static_cast<Group>(groups_[initiator_id] & 0x03u);
}

uint8_t CfgPg::groupValueFor(InitiatorId initiator_id) const noexcept {
    return static_cast<uint8_t>(groups_[initiator_id] & 0x03u);
}

Status CfgPg::mapInitiator(InitiatorId initiator_id, Group group) noexcept {
    if (pg_locked_) {
        return Status::Locked;
    }
    if (!isValidGroupValue(static_cast<uint8_t>(group))) {
        return Status::InvalidGroup;
    }
    groups_[initiator_id] = static_cast<uint8_t>(group);
    return Status::Ok;
}

Status CfgPg::mapInitiatorValue(InitiatorId initiator_id,
                                uint8_t group_value) noexcept {
    if (pg_locked_) {
        return Status::Locked;
    }
    if (!isValidGroupValue(group_value)) {
        return Status::InvalidGroup;
    }
    groups_[initiator_id] = group_value;
    return Status::Ok;
}

bool CfgPg::pgLocked() const noexcept {
    return pg_locked_;
}

Status CfgPg::lockPg() noexcept {
    pg_locked_ = true;
    return Status::Ok;
}

uint32_t CfgPg::cfgconWord() const noexcept {
    return pg_locked_ ? kCfgConPgLockBit : 0u;
}

uint32_t CfgPg::cfgpgWord() const noexcept {
    uint32_t word = 0;
    for (std::size_t initiator = 0; initiator < 16; ++initiator) {
        word |= static_cast<uint32_t>(groups_[initiator] & 0x03u)
                << (2u * initiator);
    }
    return word;
}

Status CfgPg::writeCfgconWord(uint32_t word) noexcept {
    const bool requested_lock = ((word & kCfgConPgLockBit) != 0);
    if (pg_locked_ && !requested_lock) {
        return Status::Locked;
    }
    pg_locked_ = requested_lock;
    return Status::Ok;
}

Status CfgPg::writeCfgpgWord(uint32_t word) noexcept {
    if (pg_locked_) {
        return Status::Locked;
    }
    for (std::size_t initiator = 0; initiator < 16; ++initiator) {
        groups_[initiator] =
            static_cast<uint8_t>((word >> (2u * initiator)) & 0x03u);
    }
    return Status::Ok;
}

const std::array<uint8_t, kInitiatorIdCount>& CfgPg::groupTable() const noexcept {
    return groups_;
}

void CfgPg::reset() noexcept {
    groups_.fill(0);
    pg_locked_ = false;
}

SbaTarget::SbaTarget(uint8_t target_id) noexcept : target_id_(target_id) {
    refreshRegisterImage();
}

uint8_t SbaTarget::targetId() const noexcept {
    return target_id_;
}

void SbaTarget::reset() noexcept {
    regions_.fill(RegionConfig{});
    fault_ = FaultRecord{};
    econ_ = 0;
    register_image_.fill(0);
    refreshRegisterImage();
}

Status SbaTarget::loadRegions(const RegionSet& requested) noexcept {
    const Status validation = validateRegionSet(requested, regions_);
    if (validation != Status::Ok) {
        return validation;
    }
    regions_ = requested;
    refreshRegisterImage();
    return Status::Ok;
}

Status SbaTarget::configureRegion(uint8_t region_index,
                                 const RegionConfig& region) noexcept {
    if (region_index >= kRegionCount) {
        return Status::InvalidRegionIndex;
    }
    RegionSet candidate = regions_;
    candidate[region_index] = region;
    return loadRegions(candidate);
}

Status SbaTarget::setPermissionMasks(uint8_t region_index,
                                     uint8_t read_groups,
                                     uint8_t write_groups) noexcept {
    if (region_index >= kRegionCount) {
        return Status::InvalidRegionIndex;
    }
    if (read_groups > 0x0Fu || write_groups > 0x0Fu) {
        return Status::InvalidMask;
    }
    if (regions_[region_index].locked) {
        return Status::Locked;
    }
    regions_[region_index].read_groups = read_groups;
    regions_[region_index].write_groups = write_groups;
    refreshRegisterImage();
    return Status::Ok;
}

Status SbaTarget::lockRegion(uint8_t region_index) noexcept {
    if (region_index >= kRegionCount) {
        return Status::InvalidRegionIndex;
    }
    if (regions_[region_index].locked) {
        return Status::Ok;
    }
    regions_[region_index].locked = true;
    refreshRegisterImage();
    return Status::Ok;
}

const RegionConfig& SbaTarget::region(uint8_t region_index) const noexcept {
    return regions_[region_index < kRegionCount ? region_index : 0];
}

const RegionSet& SbaTarget::regions() const noexcept {
    return regions_;
}

uint32_t SbaTarget::readRegister32(RegisterId register_id) const noexcept {
    const std::size_t offset = registerWordOffset(register_id);
    return loadLittleEndian32(register_image_.data() + offset);
}

Status SbaTarget::writeRegister32(RegisterId register_id, uint32_t value) noexcept {
    if (register_id >= RegisterId::Region0 &&
        register_id <= RegisterId::Region7) {
        const uint8_t index = static_cast<uint8_t>(
            static_cast<unsigned>(register_id) -
            static_cast<unsigned>(RegisterId::Region0));
        const RegionRegisterFields fields = decodeRegionRegister(value);
        RegionConfig candidate = regions_[index];
        candidate.base = fields.base;
        candidate.size_code = fields.size_code;
        candidate.locked = fields.locked;
        return configureRegion(index, candidate);
    }

    if (register_id >= RegisterId::Read0 && register_id <= RegisterId::Read7) {
        const uint8_t index = static_cast<uint8_t>(
            static_cast<unsigned>(register_id) -
            static_cast<unsigned>(RegisterId::Read0));
        return setPermissionMasks(index, static_cast<uint8_t>(value & 0x0Fu),
                                   regions_[index].write_groups);
    }

    if (register_id >= RegisterId::Write0 && register_id <= RegisterId::Write7) {
        const uint8_t index = static_cast<uint8_t>(
            static_cast<unsigned>(register_id) -
            static_cast<unsigned>(RegisterId::Write0));
        return setPermissionMasks(index, regions_[index].read_groups,
                                   static_cast<uint8_t>(value & 0x0Fu));
    }

    switch (register_id) {
    case RegisterId::ErrorControl:
        return writeErrorControl(value);
    case RegisterId::SingleErrorClear:
        return (value & 0x01u) != 0 ? clearSingleError() : Status::Ok;
    case RegisterId::MultipleErrorClear:
        return (value & 0x01u) != 0 ? clearMultipleError() : Status::Ok;
    case RegisterId::ErrorLog1:
    case RegisterId::ErrorLog2:
        return Status::Ok;
    default:
        return Status::InvalidRegister;
    }
}

const std::array<uint8_t, kRegisterImageBytes>&
SbaTarget::registerImage() const noexcept {
    return register_image_;
}

uint32_t SbaTarget::elog1() const noexcept {
    uint32_t word = 0;
    if (fault_.multiple) {
        word |= kElogMultiBit;
    }
    word |= (static_cast<uint32_t>(fault_.initiator_id) <<
             kElogInitiatorShift) & kElogInitiatorMask;
    word |= static_cast<uint32_t>(fault_.code) & kElogCodeMask;
    return word;
}

uint32_t SbaTarget::elog2() const noexcept {
    return fault_.address;
}

uint32_t SbaTarget::econ() const noexcept {
    return econ_;
}

Status SbaTarget::writeErrorControl(uint32_t word) noexcept {
    econ_ = word;
    refreshRegisterImage();
    return Status::Ok;
}

const FaultRecord& SbaTarget::firstFault() const noexcept {
    return fault_;
}

bool SbaTarget::faultLatched() const noexcept {
    return fault_.latched;
}

bool SbaTarget::multipleErrors() const noexcept {
    return fault_.multiple;
}

void SbaTarget::clearFaultState() noexcept {
    fault_ = FaultRecord{};
    refreshRegisterImage();
}

void SbaTarget::clearFault() noexcept {
    clearFaultState();
}

Status SbaTarget::clearSingleError() noexcept {
    if (fault_.latched && !fault_.multiple) {
        clearFaultState();
    }
    return Status::Ok;
}

Status SbaTarget::clearMultipleError() noexcept {
    clearFaultState();
    return Status::Ok;
}

Verdict SbaTarget::evaluate(const CfgPg& groups,
                            const Transaction& transaction) const noexcept {
    Verdict verdict;
    verdict.resolved_group = groups.groupValueFor(transaction.initiator_id);
    const Group real_group = groups.groupFor(transaction.initiator_id);

    if (transaction.length == 0) {
        verdict.status = Status::InvalidLength;
        return verdict;
    }

    const uint64_t begin = static_cast<uint64_t>(transaction.address);
    const uint64_t end = begin + static_cast<uint64_t>(transaction.length);
    if (end > kU32AddressSpaceBytes) {
        verdict.status = Status::AddressWrap;
        return verdict;
    }

    uint8_t selected_foreground = 0xFFu;
    for (uint8_t index = 1; index < kRegionCount; ++index) {
        const RegionConfig& region = regions_[index];
        if (region.size_code == 0) {
            continue;
        }
        const uint64_t region_begin = static_cast<uint64_t>(region.base);
        const uint64_t region_end = regionEnd(region);
        if (begin >= region_begin && begin < region_end) {
            selected_foreground = index;
            break;
        }
    }

    const RegionConfig* selected_region = nullptr;
    if (selected_foreground != 0xFFu) {
        const RegionConfig& region = regions_[selected_foreground];
        const uint32_t size = decodeSizeCode(region.size_code);
        const uint64_t region_end =
            static_cast<uint64_t>(region.base) + static_cast<uint64_t>(size);

        verdict.region_index = selected_foreground;
        verdict.base = region.base;
        verdict.size = size;

        if (end > region_end) {
            verdict.status = Status::CrossRegionBoundary;
            return verdict;
        }
        selected_region = &region;
    } else {
        for (uint8_t index = 1; index < kRegionCount; ++index) {
            const RegionConfig& region = regions_[index];
            if (region.size_code == 0) {
                continue;
            }
            const uint64_t region_begin = static_cast<uint64_t>(region.base);
            const uint64_t region_end = regionEnd(region);
            if (intervalsIntersect(begin, end, region_begin, region_end)) {
                verdict.region_index = index;
                verdict.base = region.base;
                verdict.size = decodeSizeCode(region.size_code);
                verdict.status = Status::CrossRegionBoundary;
                return verdict;
            }
        }

        selected_region = &regions_[0];
        verdict.region_index = 0;
        verdict.base = regions_[0].base;
    }

    const uint8_t mask = transaction.access == AccessKind::Read
                             ? selected_region->read_groups
                             : selected_region->write_groups;
    const uint8_t required_bit = groupMaskBit(real_group);
    verdict.allowed = (mask & required_bit) != 0;
    verdict.status = verdict.allowed ? Status::Ok : Status::Denied;
    return verdict;
}

Verdict SbaTarget::check(const CfgPg& groups,
                         const Transaction& transaction) noexcept {
    Verdict verdict = evaluate(groups, transaction);
    if (!verdict.allowed) {
        recordDenial(transaction, verdict);
    }
    return verdict;
}

void SbaTarget::recordDenial(const Transaction& transaction,
                             const Verdict& verdict) noexcept {
    if (!fault_.latched) {
        fault_.latched = true;
        fault_.multiple = false;
        fault_.initiator_id = transaction.initiator_id;
        fault_.address = transaction.address;
        fault_.code = static_cast<uint8_t>(faultCodeForStatus(verdict.status));
        fault_.region_index = verdict.region_index;
        fault_.access = transaction.access;
        fault_.occurrence_count = 1;
    } else {
        fault_.multiple = true;
        ++fault_.occurrence_count;
    }
    refreshRegisterImage();
}

void SbaTarget::refreshRegisterImage() noexcept {
    for (uint8_t index = 0; index < kRegionCount; ++index) {
        const RegisterId region_id = static_cast<RegisterId>(
            static_cast<unsigned>(RegisterId::Region0) + index);
        storeLittleEndian32(register_image_.data() + registerWordOffset(region_id),
                            encodeRegionRegister(regions_[index]));

        const RegisterId read_id = static_cast<RegisterId>(
            static_cast<unsigned>(RegisterId::Read0) + index);
        storeLittleEndian32(register_image_.data() + registerWordOffset(read_id),
                            encodePermissionRegister(regions_[index].read_groups));

        const RegisterId write_id = static_cast<RegisterId>(
            static_cast<unsigned>(RegisterId::Write0) + index);
        storeLittleEndian32(register_image_.data() + registerWordOffset(write_id),
                            encodePermissionRegister(regions_[index].write_groups));
    }

    storeLittleEndian32(
        register_image_.data() + registerWordOffset(RegisterId::ErrorLog1),
        elog1());
    storeLittleEndian32(
        register_image_.data() + registerWordOffset(RegisterId::ErrorLog2),
        elog2());
    storeLittleEndian32(
        register_image_.data() + registerWordOffset(RegisterId::ErrorControl),
        econ_);
}

SbaArbiter::SbaArbiter(std::size_t target_count) {
    target_count_ = target_count <= kHardwareTargetCount
                        ? target_count
                        : kHardwareTargetCount;
    for (std::size_t index = 0; index < kHardwareTargetCount; ++index) {
        targets_[index] = SbaTarget(static_cast<uint8_t>(index));
    }
}

CfgPg& SbaArbiter::cfgpg() noexcept {
    return cfgpg_;
}

const CfgPg& SbaArbiter::cfgpg() const noexcept {
    return cfgpg_;
}

std::size_t SbaArbiter::targetCount() const noexcept {
    return target_count_;
}

bool SbaArbiter::hasTarget(uint8_t target_id) const noexcept {
    return static_cast<std::size_t>(target_id) < target_count_;
}

SbaTarget& SbaArbiter::target(uint8_t target_id) {
    return targets_[static_cast<std::size_t>(target_id)];
}

const SbaTarget& SbaArbiter::target(uint8_t target_id) const {
    return targets_[static_cast<std::size_t>(target_id)];
}

Status SbaArbiter::loadRegions(uint8_t target_id,
                               const RegionSet& regions) noexcept {
    if (!hasTarget(target_id)) {
        return Status::InvalidTarget;
    }
    return targets_[static_cast<std::size_t>(target_id)].loadRegions(regions);
}

Verdict SbaArbiter::check(uint8_t target_id,
                          const Transaction& transaction) noexcept {
    if (!hasTarget(target_id)) {
        Verdict verdict;
        verdict.allowed = false;
        verdict.status = Status::InvalidTarget;
        verdict.resolved_group = cfgpg_.groupValueFor(transaction.initiator_id);
        return verdict;
    }
    return targets_[static_cast<std::size_t>(target_id)].check(cfgpg_, transaction);
}

Verdict SbaArbiter::admit(uint8_t target_id,
                          const Transaction& transaction) noexcept {
    return check(target_id, transaction);
}

void SbaArbiter::reset() noexcept {
    cfgpg_.reset();
    for (std::size_t index = 0; index < target_count_; ++index) {
        targets_[index].reset();
    }
    for (std::size_t index = target_count_; index < kHardwareTargetCount; ++index) {
        targets_[index].reset();
    }
}

}  // namespace pic32mz::sba

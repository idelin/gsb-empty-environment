#include "unisys2200/segment_engine.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

namespace unisys2200 {

namespace {

constexpr std::uint8_t kMaxGranularityShift = 31;

std::uint64_t granuleSize(std::uint8_t shift) noexcept {
    return std::uint64_t{1} << shift;
}

bool isPowerOfTwo(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

std::uint64_t splitMix64(std::uint64_t value) noexcept {
    value += UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

Status fault(FaultCode code) noexcept {
    return Status{code};
}

FaultCode validateSegmentRange(const LibraryDescriptor& descriptor,
                               Address offset, Address size) noexcept {
    if (size == 0) {
        return FaultCode::InvalidSize;
    }

    const SegmentBounds& bounds = descriptor.bounds;
    if (offset < bounds.lower || offset > bounds.upper) {
        return FaultCode::BoundsViolation;
    }

    const Address lastOffset = offset + size - 1;
    if (lastOffset < offset || lastOffset > bounds.upper) {
        return FaultCode::BoundsViolation;
    }

    if ((offset % granuleSize(bounds.granularityShift)) != 0) {
        return FaultCode::GranularityViolation;
    }

    if (descriptor.base >
        std::numeric_limits<Address>::max() - offset) {
        return FaultCode::AddressOverflow;
    }

    return FaultCode::None;
}

} // namespace

std::string_view faultName(FaultCode code) noexcept {
    switch (code) {
    case FaultCode::None:
        return "none";
    case FaultCode::InvalidLevel:
        return "invalid BDT level";
    case FaultCode::InvalidDescriptor:
        return "invalid library descriptor";
    case FaultCode::DescriptorExists:
        return "descriptor already exists";
    case FaultCode::DescriptorInUse:
        return "descriptor is still referenced";
    case FaultCode::InvalidGranularity:
        return "invalid segment granularity";
    case FaultCode::InvalidGateBank:
        return "invalid gate bank";
    case FaultCode::InvalidRegister:
        return "invalid base register";
    case FaultCode::RegisterNotActive:
        return "base register is not active";
    case FaultCode::DescriptorNotFound:
        return "descriptor not found";
    case FaultCode::NotGateBank:
        return "descriptor is not a gate bank";
    case FaultCode::GateBankDataAccess:
        return "gate bank cannot be used as a data/instruction base";
    case FaultCode::GateRequired:
        return "a gate is required for this transfer";
    case FaultCode::CrossDomainRequiresGate:
        return "cross-domain access requires a gate";
    case FaultCode::PrivilegeEscalation:
        return "direct transfer would raise privilege";
    case FaultCode::UnauthorizedBaseSwitch:
        return "unauthorized active base register switch";
    case FaultCode::NoPermission:
        return "access is not permitted by GAP/SAP";
    case FaultCode::BoundsViolation:
        return "access exceeds segment L/U bounds";
    case FaultCode::GranularityViolation:
        return "access violates segment granularity";
    case FaultCode::AddressOverflow:
        return "physical address overflow";
    case FaultCode::InvalidSize:
        return "zero-size access";
    case FaultCode::InstructionBaseDataAccess:
        return "B0 is reserved for instruction fetch";
    case FaultCode::FetchRequiresB0:
        return "instruction fetch must use B0";
    case FaultCode::InvalidReturnAddress:
        return "invalid CALL return address";
    case FaultCode::InvalidGateOffset:
        return "invalid gate entry offset";
    case FaultCode::GateEntryNotFound:
        return "gate entry not found";
    case FaultCode::InvalidReplacementKey:
        return "gate replacement key does not fit target lock";
    case FaultCode::InvalidGateTarget:
        return "gate target is not enterable with the replacement key";
    case FaultCode::RcsEmpty:
        return "return control stack is empty";
    case FaultCode::ForgedReturnFrame:
        return "return frame is forged or stale";
    }
    return "unknown fault";
}

SegmentIsolationEngine::SegmentIsolationEngine(AccessKey initialKey) noexcept
    : accessKey_(initialKey),
      tokenSecret_(splitMix64(
          static_cast<std::uint64_t>(
              std::chrono::steady_clock::now().time_since_epoch().count()) ^
          static_cast<std::uint64_t>(
              reinterpret_cast<std::uintptr_t>(this)))) {}

AccessKey SegmentIsolationEngine::accessKey() const noexcept {
    return accessKey_;
}

std::array<BaseRegisterState, kBaseRegisterCount>
SegmentIsolationEngine::baseRegisters() const {
    return bases_;
}

BaseRegisterState SegmentIsolationEngine::baseRegister(
    std::uint8_t index) const noexcept {
    if (index >= kBaseRegisterCount) {
        return {};
    }
    return bases_[index];
}

std::size_t SegmentIsolationEngine::rcsDepth() const noexcept {
    return rcs_.size();
}

bool SegmentIsolationEngine::hasPendingReturn() const noexcept {
    return !rcs_.empty();
}

const LibraryDescriptor* SegmentIsolationEngine::descriptor(
    DescriptorRef ref) const noexcept {
    return find(ref);
}

const LibraryDescriptor* SegmentIsolationEngine::find(
    DescriptorRef ref) const noexcept {
    if (ref.level >= kBdtLevelCount) {
        return nullptr;
    }
    const auto& table = bdt_[ref.level];
    const auto it = table.find(ref.id);
    if (it == table.end()) {
        return nullptr;
    }
    return &it->second;
}

Status SegmentIsolationEngine::validateDescriptor(
    const LibraryDescriptor& descriptor) noexcept {
    const std::uint8_t shift = descriptor.bounds.granularityShift;
    if (shift > kMaxGranularityShift) {
        return fault(FaultCode::InvalidGranularity);
    }

    const std::uint64_t granule = granuleSize(shift);
    if ((descriptor.base % granule) != 0 ||
        (descriptor.bounds.lower % granule) != 0) {
        return fault(FaultCode::InvalidGranularity);
    }

    if (descriptor.bounds.lower > descriptor.bounds.upper) {
        return fault(FaultCode::InvalidDescriptor);
    }

    if (!descriptor.gateBank.has_value()) {
        return Status{};
    }

    const GateBank& bank = *descriptor.gateBank;
    if (bank.gateSize == 0 || !isPowerOfTwo(bank.gateSize)) {
        return fault(FaultCode::InvalidGateBank);
    }

    std::vector<Address> offsets;
    offsets.reserve(bank.entries.size());
    for (const GateEntry& entry : bank.entries) {
        if (entry.target.level >= kBdtLevelCount) {
            return fault(FaultCode::InvalidGateBank);
        }
        if (entry.offset < descriptor.bounds.lower ||
            entry.offset > descriptor.bounds.upper ||
            (entry.offset % bank.gateSize) != 0) {
            return fault(FaultCode::InvalidGateBank);
        }

        if (std::find(offsets.begin(), offsets.end(), entry.offset) !=
            offsets.end()) {
            return fault(FaultCode::InvalidGateBank);
        }
        offsets.push_back(entry.offset);
    }

    return Status{};
}

Status SegmentIsolationEngine::installDescriptor(
    std::uint8_t level, DescriptorId id, LibraryDescriptor descriptor) {
    if (level >= kBdtLevelCount) {
        return fault(FaultCode::InvalidLevel);
    }
    if (find({level, id}) != nullptr) {
        return fault(FaultCode::DescriptorExists);
    }

    const Status validation = validateDescriptor(descriptor);
    if (!validation.ok()) {
        return validation;
    }

    bdt_[level].emplace(id, std::move(descriptor));
    return Status{};
}

Status SegmentIsolationEngine::removeDescriptor(DescriptorRef ref) {
    if (ref.level >= kBdtLevelCount) {
        return fault(FaultCode::InvalidLevel);
    }
    if (find(ref) == nullptr) {
        return fault(FaultCode::DescriptorNotFound);
    }

    for (const BaseRegisterState& base : bases_) {
        if (base.active && base.descriptor == ref) {
            return fault(FaultCode::DescriptorInUse);
        }
    }

    for (const RcsFrame& frame : rcs_) {
        if (frame.calleeB0.descriptor == ref) {
            return fault(FaultCode::DescriptorInUse);
        }
        for (const BaseRegisterState& base : frame.callerBases) {
            if (base.active && base.descriptor == ref) {
                return fault(FaultCode::DescriptorInUse);
            }
        }
    }

    bdt_[ref.level].erase(ref.id);
    return Status{};
}

Status SegmentIsolationEngine::setAccessKey(AccessKey newKey) noexcept {
    if (newKey.domain != accessKey_.domain) {
        return fault(FaultCode::CrossDomainRequiresGate);
    }
    if (newKey.ring < accessKey_.ring) {
        return fault(FaultCode::PrivilegeEscalation);
    }

    accessKey_ = newKey;
    return Status{};
}

Permissions SegmentIsolationEngine::selectedPermissions(
    const AccessKey& key, const LibraryDescriptor& descriptor) noexcept {
    return key.matches(descriptor.accessLock) ? descriptor.sap
                                               : descriptor.gap;
}

Status SegmentIsolationEngine::validateBaseBinding(
    const LibraryDescriptor& descriptor, const AccessKey& key) const noexcept {
    if (descriptor.gateBank.has_value()) {
        return fault(FaultCode::GateBankDataAccess);
    }
    if (descriptor.accessLock.domain != key.domain) {
        return fault(FaultCode::CrossDomainRequiresGate);
    }
    if (descriptor.accessLock.ring < key.ring) {
        return fault(FaultCode::UnauthorizedBaseSwitch);
    }

    const Permissions permissions = selectedPermissions(key, descriptor);
    if (!permissions.any()) {
        return fault(FaultCode::NoPermission);
    }
    return Status{};
}

Status SegmentIsolationEngine::validateInstructionBinding(
    const LibraryDescriptor& descriptor, const AccessKey& key) const noexcept {
    const Status binding = validateBaseBinding(descriptor, key);
    if (!binding.ok()) {
        return binding;
    }

    const Permissions permissions = selectedPermissions(key, descriptor);
    if (!permissions.execute) {
        return fault(FaultCode::NoPermission);
    }
    return Status{};
}

Status SegmentIsolationEngine::activateBaseRegister(
    std::uint8_t index, DescriptorRef ref) {
    if (index >= kBaseRegisterCount) {
        return fault(FaultCode::InvalidRegister);
    }

    const LibraryDescriptor* target = find(ref);
    if (target == nullptr) {
        return fault(FaultCode::DescriptorNotFound);
    }

    const Status validation =
        index == 0 ? validateInstructionBinding(*target, accessKey_)
                   : validateBaseBinding(*target, accessKey_);
    if (!validation.ok()) {
        return validation;
    }

    std::array<BaseRegisterState, kBaseRegisterCount> newBases = bases_;
    newBases[index] = BaseRegisterState{true, ref};
    bases_ = newBases;
    return Status{};
}

Status SegmentIsolationEngine::activateBaseRegister(std::uint8_t index,
                                                    std::uint8_t level,
                                                    DescriptorId id) {
    return activateBaseRegister(index, DescriptorRef{level, id});
}

Status SegmentIsolationEngine::deactivateBaseRegister(
    std::uint8_t index) noexcept {
    if (index >= kBaseRegisterCount) {
        return fault(FaultCode::InvalidRegister);
    }

    std::array<BaseRegisterState, kBaseRegisterCount> newBases = bases_;
    newBases[index] = {};
    bases_ = newBases;
    return Status{};
}

AccessResult SegmentIsolationEngine::translateWithKey(
    AccessType type, std::uint8_t baseRegisterIndex, Address offset,
    Address size, const AccessKey& key,
    const std::array<BaseRegisterState, kBaseRegisterCount>& bases)
    const noexcept {
    AccessResult result;

    if (baseRegisterIndex >= kBaseRegisterCount) {
        result.status = fault(FaultCode::InvalidRegister);
        return result;
    }

    if (type == AccessType::Execute && baseRegisterIndex != 0) {
        result.status = fault(FaultCode::FetchRequiresB0);
        return result;
    }
    if (type != AccessType::Execute && baseRegisterIndex == 0) {
        result.status = fault(FaultCode::InstructionBaseDataAccess);
        return result;
    }

    const BaseRegisterState& base = bases[baseRegisterIndex];
    if (!base.active) {
        result.status = fault(FaultCode::RegisterNotActive);
        return result;
    }

    const LibraryDescriptor* target = find(base.descriptor);
    if (target == nullptr) {
        result.status = fault(FaultCode::DescriptorNotFound);
        return result;
    }
    if (target->gateBank.has_value()) {
        result.status = fault(FaultCode::GateBankDataAccess);
        return result;
    }

    const FaultCode rangeFault = validateSegmentRange(*target, offset, size);
    if (rangeFault != FaultCode::None) {
        result.status = fault(rangeFault);
        return result;
    }

    const Permissions permissions = selectedPermissions(key, *target);
    if (!permissions.allows(type)) {
        result.status = fault(FaultCode::NoPermission);
        return result;
    }

    result.physicalAddress = target->base + offset;
    return result;
}

AccessResult SegmentIsolationEngine::translate(
    AccessType type, std::uint8_t baseRegisterIndex, Address offset,
    Address size) const noexcept {
    return translateWithKey(type, baseRegisterIndex, offset, size, accessKey_,
                            bases_);
}

AccessResult SegmentIsolationEngine::read(std::uint8_t baseRegisterIndex,
                                          Address offset,
                                          Address size) const noexcept {
    return translate(AccessType::Read, baseRegisterIndex, offset, size);
}

AccessResult SegmentIsolationEngine::write(std::uint8_t baseRegisterIndex,
                                           Address offset,
                                           Address size) const noexcept {
    return translate(AccessType::Write, baseRegisterIndex, offset, size);
}

AccessResult SegmentIsolationEngine::fetch(Address offset,
                                           Address size) const noexcept {
    return translate(AccessType::Execute, 0, offset, size);
}

bool SegmentIsolationEngine::validateReturnAddress(
    Address returnOffset, AccessKey key, const BaseRegisterState& b0)
    const noexcept {
    if (!b0.active) {
        return false;
    }

    const LibraryDescriptor* target = find(b0.descriptor);
    if (target == nullptr || target->gateBank.has_value()) {
        return false;
    }
    if (validateSegmentRange(*target, returnOffset, 1) != FaultCode::None) {
        return false;
    }

    return selectedPermissions(key, *target).execute;
}

std::uint64_t SegmentIsolationEngine::nextToken() noexcept {
    const std::uint64_t id = nextTokenId_++;
    std::uint64_t token = splitMix64(tokenSecret_ ^
                                     splitMix64(id + UINT64_C(0x517cc1b727220a95)));
    if (token == 0) {
        token = splitMix64(tokenSecret_ + id + 1);
    }
    if (token == 0) {
        token = 1;
    }
    return token;
}

TransferResult SegmentIsolationEngine::directTransfer(
    bool isCall, DescriptorRef destination, Address offset,
    Address returnOffset) {
    TransferResult result;

    const LibraryDescriptor* target = find(destination);
    if (target == nullptr) {
        result.status = fault(FaultCode::DescriptorNotFound);
        return result;
    }
    if (target->gateBank.has_value()) {
        result.status = fault(FaultCode::GateRequired);
        return result;
    }
    if (target->accessLock.ring < accessKey_.ring &&
        target->accessLock.domain == accessKey_.domain) {
        result.status = fault(FaultCode::PrivilegeEscalation);
        return result;
    }

    const Status binding = validateInstructionBinding(*target, accessKey_);
    if (!binding.ok()) {
        if (binding.code == FaultCode::UnauthorizedBaseSwitch) {
            result.status = fault(FaultCode::PrivilegeEscalation);
        } else {
            result.status = binding;
        }
        return result;
    }

    const FaultCode targetRange =
        validateSegmentRange(*target, offset, 1);
    if (targetRange != FaultCode::None) {
        result.status = fault(targetRange);
        return result;
    }

    if (isCall &&
        !validateReturnAddress(returnOffset, accessKey_, bases_[0])) {
        result.status = fault(FaultCode::InvalidReturnAddress);
        return result;
    }

    std::array<BaseRegisterState, kBaseRegisterCount> newBases = bases_;
    newBases[0] = BaseRegisterState{true, destination};

    std::vector<RcsFrame> newRcs;
    std::uint64_t token = 0;
    if (isCall) {
        token = nextToken();
        RcsFrame frame;
        frame.token = token;
        frame.callerKey = accessKey_;
        frame.callerBases = bases_;
        frame.calleeB0 = newBases[0];
        frame.returnOffset = returnOffset;
        frame.calleeKey = accessKey_;

        newRcs = rcs_;
        newRcs.push_back(frame);
    }

    bases_ = newBases;
    if (isCall) {
        rcs_ = std::move(newRcs);
    }

    result.nextOffset = offset;
    result.accessKey = accessKey_;
    result.rcsToken = token;
    return result;
}

TransferResult SegmentIsolationEngine::gateTransfer(
    bool isCall, DescriptorRef gateBankRef, Address entryOffset,
    Address returnOffset) {
    TransferResult result;

    const LibraryDescriptor* gateDescriptor = find(gateBankRef);
    if (gateDescriptor == nullptr) {
        result.status = fault(FaultCode::DescriptorNotFound);
        return result;
    }
    if (!gateDescriptor->gateBank.has_value()) {
        result.status = fault(FaultCode::NotGateBank);
        return result;
    }

    if (gateDescriptor->accessLock.domain != accessKey_.domain) {
        result.status = fault(FaultCode::CrossDomainRequiresGate);
        return result;
    }

    const Permissions gatePermissions =
        selectedPermissions(accessKey_, *gateDescriptor);
    if (!gatePermissions.execute) {
        result.status = fault(FaultCode::NoPermission);
        return result;
    }

    const GateBank& bank = *gateDescriptor->gateBank;
    const FaultCode rangeFault =
        validateSegmentRange(*gateDescriptor, entryOffset, 1);
    if (rangeFault != FaultCode::None) {
        result.status = fault(rangeFault);
        return result;
    }
    if ((entryOffset % bank.gateSize) != 0) {
        result.status = fault(FaultCode::InvalidGateOffset);
        return result;
    }

    const GateEntry* entry = nullptr;
    for (const GateEntry& candidate : bank.entries) {
        if (candidate.offset == entryOffset) {
            entry = &candidate;
            break;
        }
    }
    if (entry == nullptr) {
        result.status = fault(FaultCode::GateEntryNotFound);
        return result;
    }

    const LibraryDescriptor* target = find(entry->target);
    if (target == nullptr) {
        result.status = fault(FaultCode::DescriptorNotFound);
        return result;
    }
    if (target->gateBank.has_value()) {
        result.status = fault(FaultCode::InvalidGateTarget);
        return result;
    }

    if (!entry->replacementKey.matches(target->accessLock)) {
        result.status = fault(FaultCode::InvalidReplacementKey);
        return result;
    }

    const FaultCode targetRange =
        validateSegmentRange(*target, entry->targetOffset, 1);
    if (targetRange != FaultCode::None) {
        result.status = fault(targetRange);
        return result;
    }

    if (!selectedPermissions(entry->replacementKey, *target).execute) {
        result.status = fault(FaultCode::InvalidGateTarget);
        return result;
    }

    if (isCall &&
        !validateReturnAddress(returnOffset, accessKey_, bases_[0])) {
        result.status = fault(FaultCode::InvalidReturnAddress);
        return result;
    }

    std::array<BaseRegisterState, kBaseRegisterCount> newBases = bases_;
    newBases[0] = BaseRegisterState{true, entry->target};

    std::vector<RcsFrame> newRcs;
    std::uint64_t token = 0;
    if (isCall) {
        token = nextToken();
        RcsFrame frame;
        frame.token = token;
        frame.callerKey = accessKey_;
        frame.callerBases = bases_;
        frame.calleeB0 = newBases[0];
        frame.returnOffset = returnOffset;
        frame.calleeKey = entry->replacementKey;

        newRcs = rcs_;
        newRcs.push_back(frame);
    }

    accessKey_ = entry->replacementKey;
    bases_ = newBases;
    if (isCall) {
        rcs_ = std::move(newRcs);
    }

    result.nextOffset = entry->targetOffset;
    result.accessKey = accessKey_;
    result.rcsToken = token;
    return result;
}

TransferResult SegmentIsolationEngine::call(DescriptorRef destination,
                                            Address offset,
                                            Address returnOffset) {
    const LibraryDescriptor* target = find(destination);
    if (target == nullptr) {
        TransferResult result;
        result.status = fault(FaultCode::DescriptorNotFound);
        return result;
    }
    if (target->gateBank.has_value()) {
        return gateTransfer(true, destination, offset, returnOffset);
    }
    return directTransfer(true, destination, offset, returnOffset);
}

TransferResult SegmentIsolationEngine::call(std::uint8_t level,
                                            DescriptorId id, Address offset,
                                            Address returnOffset) {
    return call(DescriptorRef{level, id}, offset, returnOffset);
}

TransferResult SegmentIsolationEngine::goTo(DescriptorRef destination,
                                            Address offset) {
    const LibraryDescriptor* target = find(destination);
    if (target == nullptr) {
        TransferResult result;
        result.status = fault(FaultCode::DescriptorNotFound);
        return result;
    }
    if (target->gateBank.has_value()) {
        return gateTransfer(false, destination, offset, 0);
    }
    return directTransfer(false, destination, offset, 0);
}

TransferResult SegmentIsolationEngine::goTo(std::uint8_t level,
                                            DescriptorId id,
                                            Address offset) {
    return goTo(DescriptorRef{level, id}, offset);
}

TransferResult SegmentIsolationEngine::returnFromRcs(std::uint64_t token) {
    TransferResult result;
    if (rcs_.empty()) {
        result.status = fault(FaultCode::RcsEmpty);
        return result;
    }

    const RcsFrame frame = rcs_.back();
    if (token == 0 || token != frame.token) {
        result.status = fault(FaultCode::ForgedReturnFrame);
        return result;
    }

    if (accessKey_ != frame.calleeKey || bases_[0] != frame.calleeB0) {
        result.status = fault(FaultCode::ForgedReturnFrame);
        return result;
    }

    std::array<BaseRegisterState, kBaseRegisterCount> restoredBases =
        frame.callerBases;
    std::vector<RcsFrame> newRcs = rcs_;
    newRcs.pop_back();

    accessKey_ = frame.callerKey;
    bases_ = restoredBases;
    rcs_ = std::move(newRcs);

    result.nextOffset = frame.returnOffset;
    result.accessKey = accessKey_;
    return result;
}

} // namespace unisys2200

#include "gsb/spu/spu.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace gsb::spu {

const char* accessTypeName(AccessType access) {
    switch (access) {
        case AccessType::Read:
            return "READ";
        case AccessType::Write:
            return "WRITE";
        case AccessType::Execute:
            return "EXECUTE";
    }
    return "UNKNOWN";
}

const char* busSecurityName(BusSecurity security) {
    return security == BusSecurity::Secure ? "SECURE" : "NON_SECURE";
}

const char* secureMappingName(SecureMapping mapping) {
    switch (mapping) {
        case SecureMapping::FixedNonSecure:
            return "FIXED_NON_SECURE";
        case SecureMapping::FixedSecure:
            return "FIXED_SECURE";
        case SecureMapping::Programmable:
            return "PROGRAMMABLE";
        case SecureMapping::SplitDomain:
            return "SPLIT_DOMAIN";
    }
    return "UNKNOWN";
}

const char* blockKindName(BlockKind kind) {
    switch (kind) {
        case BlockKind::Flash:
            return "FLASH";
        case BlockKind::Ram:
            return "RAM";
        case BlockKind::Unmanaged:
            return "UNMANAGED";
    }
    return "UNKNOWN";
}

const char* faultClassName(FaultClass fault) {
    switch (fault) {
        case FaultClass::None:
            return "NONE";
        case FaultClass::SecureFault:
            return "SECURE_FAULT";
        case FaultClass::PermissionDenied:
            return "PERMISSION_DENIED";
        case FaultClass::PeripheralNotPresent:
            return "PERIPHERAL_NOT_PRESENT";
        case FaultClass::MappingRuleViolation:
            return "MAPPING_RULE_VIOLATION";
        case FaultClass::DmaProtectionViolation:
            return "DMA_PROTECTION_VIOLATION";
        case FaultClass::PinAccessDenied:
            return "PIN_ACCESS_DENIED";
        case FaultClass::PinDomainMismatch:
            return "PIN_DOMAIN_MISMATCH";
        case FaultClass::UnmanagedAddress:
            return "UNMANAGED_ADDRESS";
        case FaultClass::InvalidTransaction:
            return "INVALID_TRANSACTION";
    }
    return "UNKNOWN";
}

const char* violationSourceName(ViolationSource source) {
    switch (source) {
        case ViolationSource::Cpu:
            return "CPU";
        case ViolationSource::Dma:
            return "DMA";
        case ViolationSource::Gpio:
            return "GPIO";
        case ViolationSource::Register:
            return "REGISTER";
    }
    return "UNKNOWN";
}

const char* writeStatusName(WriteStatus status) {
    switch (status) {
        case WriteStatus::Accepted:
            return "ACCEPTED";
        case WriteStatus::OutOfRange:
            return "OUT_OF_RANGE";
        case WriteStatus::Locked:
            return "LOCKED";
        case WriteStatus::ReservedBits:
            return "RESERVED_BITS";
        case WriteStatus::ImmutableSecurityAttribute:
            return "IMMUTABLE_SECURITY_ATTRIBUTE";
        case WriteStatus::InvalidMapping:
            return "INVALID_MAPPING";
    }
    return "UNKNOWN";
}

std::uint32_t RegionState::perm() const noexcept {
    std::uint32_t value = 0;
    if (read) {
        value |= kRegionReadBit;
    }
    if (write) {
        value |= kRegionWriteBit;
    }
    if (execute) {
        value |= kRegionExecuteBit;
    }
    if (secure) {
        value |= kRegionSecureBit;
    }
    if (locked) {
        value |= kRegionLockBit;
    }
    return value;
}

RegionState RegionState::fromPerm(std::uint32_t perm) {
    RegionState state;
    state.read = (perm & kRegionReadBit) != 0;
    state.write = (perm & kRegionWriteBit) != 0;
    state.execute = (perm & kRegionExecuteBit) != 0;
    state.secure = (perm & kRegionSecureBit) != 0;
    state.locked = (perm & kRegionLockBit) != 0;
    return state;
}

std::uint32_t PeripheralState::perm() const noexcept {
    std::uint32_t value = 0;
    if (secure) {
        value |= kPeripheralSecureBit;
    }
    if (dma_secure) {
        value |= kPeripheralDmaSecureBit;
    }
    if (present) {
        value |= kPeripheralPresentBit;
    }
    if (locked) {
        value |= kPeripheralLockBit;
    }
    value |= (static_cast<std::uint32_t>(mapping) & 0x3u) << kPeripheralMappingShift;
    return value;
}

PeripheralState PeripheralState::fromPerm(std::uint32_t perm) {
    PeripheralState state;
    state.secure = (perm & kPeripheralSecureBit) != 0;
    state.dma_secure = (perm & kPeripheralDmaSecureBit) != 0;
    state.present = (perm & kPeripheralPresentBit) != 0;
    state.locked = (perm & kPeripheralLockBit) != 0;
    state.mapping = static_cast<SecureMapping>(
        (perm & kPeripheralMappingMask) >> kPeripheralMappingShift);
    return state;
}

std::uint32_t ExternalDomainState::perm() const noexcept {
    std::uint32_t value = 0;
    if (secure) {
        value |= kExternalDomainSecureBit;
    }
    if (locked) {
        value |= kExternalDomainLockBit;
    }
    return value;
}

ExternalDomainState ExternalDomainState::fromPerm(std::uint32_t perm) {
    ExternalDomainState state;
    state.secure = (perm & kExternalDomainSecureBit) != 0;
    state.locked = (perm & kExternalDomainLockBit) != 0;
    return state;
}

Spu::Spu(const SpuConfig& config) : config_(config) {
    validateConfig();
    hardReset();
}

void Spu::validateConfig() const {
    if (config_.flash_region_count == 0 || config_.ram_region_count == 0 ||
        config_.peripheral_count == 0 || config_.external_domain_count == 0 ||
        config_.gpio_port_count == 0 || config_.gpio_pin_count == 0) {
        throw std::invalid_argument("SPU table counts must be non-zero");
    }
    if (config_.gpio_pin_count > 32) {
        throw std::invalid_argument("SPU GPIO ports support at most 32 pins");
    }
    if (config_.external_domain_count > 255) {
        throw std::invalid_argument("SPU external domain IDs are 8-bit");
    }

    const std::uint64_t flash_bytes =
        static_cast<std::uint64_t>(config_.flash_region_count) * kFlashRegionSizeBytes;
    const std::uint64_t ram_bytes =
        static_cast<std::uint64_t>(config_.ram_region_count) * kRamRegionSizeBytes;

    if (config_.flash_base > std::numeric_limits<std::uint64_t>::max() - flash_bytes ||
        config_.ram_base > std::numeric_limits<std::uint64_t>::max() - ram_bytes) {
        throw std::invalid_argument("SPU memory range overflows the address space");
    }

    const std::uint64_t flash_end = config_.flash_base + flash_bytes;
    const std::uint64_t ram_end = config_.ram_base + ram_bytes;
    if (config_.flash_base < ram_end && config_.ram_base < flash_end) {
        throw std::invalid_argument("SPU Flash and RAM ranges overlap");
    }
}

void Spu::hardReset() {
    flash_regions_.assign(config_.flash_region_count, RegionState{});
    ram_regions_.assign(config_.ram_region_count, RegionState{});
    peripherals_.assign(config_.peripheral_count, PeripheralState{});
    external_domains_.assign(config_.external_domain_count, ExternalDomainState{});
    gpio_ports_.assign(config_.gpio_port_count, GpioPortState{});

    for (GpioPortState& port : gpio_ports_) {
        port.pin_domain.assign(config_.gpio_pin_count, kNoDomain);
    }

    violations_.clear();
    violation_sequence_ = 0;
    secure_fault_count_ = 0;
    ++reset_count_;
}

const SpuConfig& Spu::config() const noexcept {
    return config_;
}

std::uint64_t Spu::resetCount() const noexcept {
    return reset_count_;
}

std::uint64_t Spu::violationCount() const noexcept {
    return violations_.size();
}

std::uint64_t Spu::secureFaultCount() const noexcept {
    return secure_fault_count_;
}

const std::vector<ViolationRecord>& Spu::violations() const noexcept {
    return violations_;
}

const ViolationRecord* Spu::lastViolation() const noexcept {
    return violations_.empty() ? nullptr : &violations_.back();
}

std::uint32_t Spu::flashRegionPerm(std::uint32_t index) const {
    const RegionState* region = flashRegion(index);
    return region == nullptr ? 0u : region->perm();
}

std::uint32_t Spu::ramRegionPerm(std::uint32_t index) const {
    const RegionState* region = ramRegion(index);
    return region == nullptr ? 0u : region->perm();
}

std::uint32_t Spu::peripheralPerm(std::uint8_t id) const {
    const PeripheralState* peripheral = this->peripheral(id);
    return peripheral == nullptr ? 0u : peripheral->perm();
}

std::uint32_t Spu::externalDomainPerm(std::uint8_t index) const {
    const ExternalDomainState* domain = externalDomain(index);
    return domain == nullptr ? 0u : domain->perm();
}

std::uint32_t Spu::gpioPortPerm(std::uint8_t port) const {
    const GpioPortState* state = gpioPort(port);
    return state == nullptr ? 0u : state->perm();
}

const RegionState* Spu::flashRegion(std::uint32_t index) const {
    return index < flash_regions_.size() ? &flash_regions_[index] : nullptr;
}

const RegionState* Spu::ramRegion(std::uint32_t index) const {
    return index < ram_regions_.size() ? &ram_regions_[index] : nullptr;
}

const PeripheralState* Spu::peripheral(std::uint8_t id) const {
    return id < peripherals_.size() ? &peripherals_[id] : nullptr;
}

const ExternalDomainState* Spu::externalDomain(std::uint8_t index) const {
    return index < external_domains_.size() ? &external_domains_[index] : nullptr;
}

const GpioPortState* Spu::gpioPort(std::uint8_t port) const {
    return port < gpio_ports_.size() ? &gpio_ports_[port] : nullptr;
}

RegisterWriteResult Spu::writeFlashRegionPerm(std::uint32_t index, std::uint32_t perm) {
    RegisterWriteResult result;
    if (index >= flash_regions_.size()) {
        result.status = WriteStatus::OutOfRange;
        return result;
    }

    RegionState& region = flash_regions_[index];
    const std::uint32_t old_perm = region.perm();
    result.current_perm = old_perm;

    if (region.locked) {
        result.status = WriteStatus::Locked;
        return result;
    }
    if ((perm & ~kRegionKnownMask) != 0) {
        result.status = WriteStatus::ReservedBits;
        return result;
    }

    region = RegionState::fromPerm(perm);
    result.current_perm = region.perm();
    result.changed = result.current_perm != old_perm;
    result.status = WriteStatus::Accepted;
    return result;
}

RegisterWriteResult Spu::writeRamRegionPerm(std::uint32_t index, std::uint32_t perm) {
    RegisterWriteResult result;
    if (index >= ram_regions_.size()) {
        result.status = WriteStatus::OutOfRange;
        return result;
    }

    RegionState& region = ram_regions_[index];
    const std::uint32_t old_perm = region.perm();
    result.current_perm = old_perm;

    if (region.locked) {
        result.status = WriteStatus::Locked;
        return result;
    }
    if ((perm & ~kRegionKnownMask) != 0) {
        result.status = WriteStatus::ReservedBits;
        return result;
    }

    region = RegionState::fromPerm(perm);
    result.current_perm = region.perm();
    result.changed = result.current_perm != old_perm;
    result.status = WriteStatus::Accepted;
    return result;
}

RegisterWriteResult Spu::writePeripheralPerm(std::uint8_t id, std::uint32_t perm) {
    RegisterWriteResult result;
    if (id >= peripherals_.size()) {
        result.status = WriteStatus::OutOfRange;
        return result;
    }

    PeripheralState& peripheral = peripherals_[id];
    const std::uint32_t old_perm = peripheral.perm();
    result.current_perm = old_perm;

    if (peripheral.locked) {
        result.status = WriteStatus::Locked;
        return result;
    }
    if ((perm & ~kPeripheralKnownMask) != 0) {
        result.status = WriteStatus::ReservedBits;
        return result;
    }

    PeripheralState next = PeripheralState::fromPerm(perm);
    next.owner_domain = peripheral.owner_domain;

    const bool current_is_fixed =
        peripheral.mapping == SecureMapping::FixedSecure ||
        peripheral.mapping == SecureMapping::FixedNonSecure;
    if (current_is_fixed && next.secure != peripheral.secure) {
        result.status = WriteStatus::ImmutableSecurityAttribute;
        return result;
    }
    if (next.mapping == SecureMapping::FixedSecure && !next.secure) {
        result.status = WriteStatus::InvalidMapping;
        return result;
    }
    if (next.mapping == SecureMapping::FixedNonSecure && next.secure) {
        result.status = WriteStatus::InvalidMapping;
        return result;
    }

    peripheral = next;
    result.current_perm = peripheral.perm();
    result.changed = result.current_perm != old_perm;
    result.status = WriteStatus::Accepted;
    return result;
}

RegisterWriteResult Spu::writeExternalDomainPerm(std::uint8_t index, std::uint32_t perm) {
    RegisterWriteResult result;
    if (index >= external_domains_.size()) {
        result.status = WriteStatus::OutOfRange;
        return result;
    }

    ExternalDomainState& domain = external_domains_[index];
    const std::uint32_t old_perm = domain.perm();
    result.current_perm = old_perm;

    if (domain.locked) {
        result.status = WriteStatus::Locked;
        return result;
    }
    if ((perm & ~kExternalDomainKnownMask) != 0) {
        result.status = WriteStatus::ReservedBits;
        return result;
    }

    domain = ExternalDomainState::fromPerm(perm);
    result.current_perm = domain.perm();
    result.changed = result.current_perm != old_perm;
    result.status = WriteStatus::Accepted;
    return result;
}

std::uint32_t Spu::supportedGpioPinMask() const {
    if (config_.gpio_pin_count == 32) {
        return 0xFFFFFFFFu;
    }
    return (1u << config_.gpio_pin_count) - 1u;
}

RegisterWriteResult Spu::writeGpioPortPerm(std::uint8_t port, std::uint32_t pin_mask) {
    RegisterWriteResult result;
    if (port >= gpio_ports_.size()) {
        result.status = WriteStatus::OutOfRange;
        return result;
    }

    GpioPortState& gpio_port = gpio_ports_[port];
    result.current_perm = gpio_port.perm();

    if (gpio_port.locked) {
        result.status = WriteStatus::Locked;
        return result;
    }

    const std::uint32_t supported_mask = supportedGpioPinMask();
    if ((pin_mask & ~supported_mask) != 0) {
        result.status = WriteStatus::ReservedBits;
        return result;
    }

    const std::uint32_t old_mask = gpio_port.secure_pin_mask;
    gpio_port.secure_pin_mask = pin_mask;
    result.current_perm = gpio_port.perm();
    result.changed = result.current_perm != old_mask;
    result.status = WriteStatus::Accepted;
    return result;
}

WriteStatus Spu::assignPeripheralDomain(std::uint8_t id, std::uint8_t domain) {
    if (id >= peripherals_.size()) {
        return WriteStatus::OutOfRange;
    }
    if (domain != kNoDomain && domain >= external_domains_.size()) {
        return WriteStatus::OutOfRange;
    }
    if (peripherals_[id].locked) {
        return WriteStatus::Locked;
    }
    peripherals_[id].owner_domain = domain;
    return WriteStatus::Accepted;
}

WriteStatus Spu::setGpioPinDomain(std::uint8_t port, std::uint8_t pin, std::uint8_t domain) {
    if (port >= gpio_ports_.size() || pin >= config_.gpio_pin_count ||
        domain >= external_domains_.size()) {
        return WriteStatus::OutOfRange;
    }
    if (gpio_ports_[port].locked) {
        return WriteStatus::Locked;
    }
    gpio_ports_[port].pin_domain[pin] = domain;
    return WriteStatus::Accepted;
}

WriteStatus Spu::configureGpioPort(
    std::uint8_t port,
    std::uint32_t secure_pin_mask,
    bool lock) {
    if (port >= gpio_ports_.size()) {
        return WriteStatus::OutOfRange;
    }
    GpioPortState& gpio_port = gpio_ports_[port];
    if (gpio_port.locked) {
        return WriteStatus::Locked;
    }
    if ((secure_pin_mask & ~supportedGpioPinMask()) != 0) {
        return WriteStatus::ReservedBits;
    }
    gpio_port.secure_pin_mask = secure_pin_mask;
    gpio_port.locked = lock;
    return WriteStatus::Accepted;
}

std::optional<Spu::MemoryLocation> Spu::locateAddress(std::uint64_t address) const {
    const std::uint64_t flash_bytes =
        static_cast<std::uint64_t>(config_.flash_region_count) * kFlashRegionSizeBytes;
    const std::uint64_t ram_bytes =
        static_cast<std::uint64_t>(config_.ram_region_count) * kRamRegionSizeBytes;

    if (address >= config_.flash_base && address - config_.flash_base < flash_bytes) {
        const std::uint64_t offset = address - config_.flash_base;
        const std::uint32_t index =
            static_cast<std::uint32_t>(offset / kFlashRegionSizeBytes);
        return MemoryLocation{
            BlockKind::Flash,
            index,
            config_.flash_base + static_cast<std::uint64_t>(index) * kFlashRegionSizeBytes,
            kFlashRegionSizeBytes,
        };
    }

    if (address >= config_.ram_base && address - config_.ram_base < ram_bytes) {
        const std::uint64_t offset = address - config_.ram_base;
        const std::uint32_t index =
            static_cast<std::uint32_t>(offset / kRamRegionSizeBytes);
        return MemoryLocation{
            BlockKind::Ram,
            index,
            config_.ram_base + static_cast<std::uint64_t>(index) * kRamRegionSizeBytes,
            kRamRegionSizeBytes,
        };
    }

    return std::nullopt;
}

bool Spu::regionAllowsAccess(
    const RegionState& region,
    AccessType access,
    BusSecurity security) {
    return regionFault(region, access, security) == FaultClass::None;
}

FaultClass Spu::regionFault(
    const RegionState& region,
    AccessType access,
    BusSecurity security) {
    if (region.secure && security == BusSecurity::NonSecure) {
        return FaultClass::SecureFault;
    }

    bool permitted = false;
    switch (access) {
        case AccessType::Read:
            permitted = region.read;
            break;
        case AccessType::Write:
            permitted = region.write;
            break;
        case AccessType::Execute:
            permitted = region.execute;
            break;
    }
    return permitted ? FaultClass::None : FaultClass::PermissionDenied;
}

BusSecurity Spu::peripheralEffectiveSecurity(const PeripheralState& peripheral) const {
    switch (peripheral.mapping) {
        case SecureMapping::FixedSecure:
            return BusSecurity::Secure;
        case SecureMapping::FixedNonSecure:
            return BusSecurity::NonSecure;
        case SecureMapping::Programmable:
            return peripheral.secure ? BusSecurity::Secure : BusSecurity::NonSecure;
        case SecureMapping::SplitDomain:
            if (peripheral.owner_domain != kNoDomain &&
                peripheral.owner_domain < external_domains_.size()) {
                return external_domains_[peripheral.owner_domain].secure
                           ? BusSecurity::Secure
                           : BusSecurity::NonSecure;
            }
            return peripheral.secure ? BusSecurity::Secure : BusSecurity::NonSecure;
    }
    return BusSecurity::NonSecure;
}

FaultClass Spu::checkMemoryRange(
    std::uint64_t address,
    std::uint32_t size,
    AccessType access,
    BusSecurity security,
    std::vector<BlockCheck>& checks) const {
    if (size == 0) {
        return FaultClass::InvalidTransaction;
    }
    if (address > std::numeric_limits<std::uint64_t>::max() - size) {
        return FaultClass::InvalidTransaction;
    }

    FaultClass first_fault = FaultClass::None;
    std::uint64_t cursor = address;
    std::uint64_t remaining = size;

    while (remaining > 0) {
        const std::optional<MemoryLocation> location = locateAddress(cursor);
        if (!location.has_value()) {
            BlockCheck check;
            check.kind = BlockKind::Unmanaged;
            check.index = 0;
            check.block_start = cursor;
            check.block_size = 0;
            check.chunk_start = cursor;
            check.chunk_size = static_cast<std::uint32_t>(remaining);
            check.access = access;
            check.secure_block = false;
            check.allowed = !config_.deny_unmanaged_address;
            check.fault = check.allowed ? FaultClass::None : FaultClass::UnmanagedAddress;
            checks.push_back(check);
            if (check.fault != FaultClass::None && first_fault == FaultClass::None) {
                first_fault = check.fault;
            }
            break;
        }

        const MemoryLocation& block = *location;
        const std::uint64_t block_end = block.block_start + block.block_size;
        const std::uint64_t chunk_end = std::min(cursor + remaining, block_end);
        const std::uint32_t chunk_size = static_cast<std::uint32_t>(chunk_end - cursor);
        const RegionState& region =
            block.kind == BlockKind::Flash ? flash_regions_[block.index]
                                            : ram_regions_[block.index];
        const FaultClass fault = regionFault(region, access, security);

        BlockCheck check;
        check.kind = block.kind;
        check.index = block.index;
        check.block_start = block.block_start;
        check.block_size = block.block_size;
        check.chunk_start = cursor;
        check.chunk_size = chunk_size;
        check.access = access;
        check.secure_block = region.secure;
        check.allowed = fault == FaultClass::None;
        check.fault = fault;
        checks.push_back(check);

        if (fault != FaultClass::None && first_fault == FaultClass::None) {
            first_fault = fault;
        }

        cursor = chunk_end;
        remaining -= chunk_size;
    }

    return first_fault;
}

void Spu::appendViolation(ViolationRecord record) {
    if (record.fault == FaultClass::SecureFault) {
        ++secure_fault_count_;
    }
    record.sequence = ++violation_sequence_;
    violations_.push_back(std::move(record));
}

ViolationRecord Spu::makeMemoryViolation(
    ViolationSource source,
    FaultClass fault,
    std::uint64_t address,
    std::uint32_t size,
    AccessType access,
    BusSecurity security,
    std::uint8_t domain,
    const std::vector<BlockCheck>& checks,
    std::optional<std::uint8_t> peripheral_id,
    std::uint8_t gpio_port,
    std::uint32_t pin_mask) const {
    ViolationRecord record;
    record.source = source;
    record.fault = fault;
    record.address = address;
    record.size = size;
    record.access = access;
    record.security = security;
    record.domain = domain;
    record.peripheral_id = peripheral_id;
    record.gpio_port = gpio_port;
    record.pin_mask = pin_mask;

    for (const BlockCheck& check : checks) {
        if (!check.allowed) {
            record.block_kind = check.kind;
            record.block_index = check.index;
            if (record.fault == FaultClass::None) {
                record.fault = check.fault;
            }
            break;
        }
    }

    record.detail = std::string("source=") + violationSourceName(source) +
                    " fault=" + faultClassName(record.fault) +
                    " access=" + accessTypeName(access) +
                    " security=" + busSecurityName(security) +
                    " domain=" + std::to_string(domain);
    return record;
}

ArbitrationResult Spu::arbitrateCpu(const CpuTransaction& transaction) {
    ArbitrationResult result;

    if (transaction.size == 0) {
        result.allowed = false;
        result.fault = FaultClass::InvalidTransaction;
        ViolationRecord violation;
        violation.source = ViolationSource::Cpu;
        violation.fault = result.fault;
        violation.address = transaction.address;
        violation.size = transaction.size;
        violation.access = transaction.access;
        violation.security = transaction.bus_security;
        violation.domain = transaction.domain;
        violation.detail = "zero-length CPU transaction";
        result.violation = violation;
        appendViolation(violation);
        return result;
    }

    if (transaction.peripheral_id.has_value()) {
        ArbitrationResult peripheral_result = arbitratePeripheralAccess(
            *transaction.peripheral_id,
            transaction.access,
            transaction.bus_security,
            transaction.domain,
            transaction.address,
            transaction.size);
        if (!peripheral_result.allowed) {
            return peripheral_result;
        }

        if (transaction.gpio_pin_mask != 0) {
            PinAccessRequest pin_request;
            pin_request.peripheral_id = transaction.peripheral_id;
            pin_request.port = transaction.gpio_port;
            pin_request.pin_mask = transaction.gpio_pin_mask;
            pin_request.access = transaction.access;
            pin_request.bus_security = transaction.bus_security;
            pin_request.domain = transaction.domain;
            pin_request.address = transaction.address;
            pin_request.size = transaction.size;
            return arbitrateGpioPins(pin_request);
        }

        return peripheral_result;
    }

    const FaultClass fault = checkMemoryRange(
        transaction.address,
        transaction.size,
        transaction.access,
        transaction.bus_security,
        result.blocks);
    result.fault = fault;
    result.allowed = fault == FaultClass::None;

    if (!result.allowed) {
        ViolationRecord violation = makeMemoryViolation(
            ViolationSource::Cpu,
            fault,
            transaction.address,
            transaction.size,
            transaction.access,
            transaction.bus_security,
            transaction.domain,
            result.blocks);
        result.violation = violation;
        appendViolation(violation);
    }

    return result;
}

ArbitrationResult Spu::arbitrateExternalDomain(
    std::uint8_t domain_id,
    const CpuTransaction& transaction) {
    if (domain_id >= external_domains_.size()) {
        ArbitrationResult result;
        result.allowed = false;
        result.fault = FaultClass::MappingRuleViolation;

        ViolationRecord violation;
        violation.source = ViolationSource::Cpu;
        violation.fault = result.fault;
        violation.address = transaction.address;
        violation.size = transaction.size;
        violation.access = transaction.access;
        violation.security = transaction.bus_security;
        violation.domain = domain_id;
        violation.peripheral_id = transaction.peripheral_id;
        violation.detail = "external domain is outside the configured table";
        result.violation = violation;
        appendViolation(violation);
        return result;
    }

    CpuTransaction domain_transaction = transaction;
    domain_transaction.domain = domain_id;
    domain_transaction.bus_security =
        external_domains_[domain_id].secure ? BusSecurity::Secure
                                            : BusSecurity::NonSecure;
    return arbitrateCpu(domain_transaction);
}

ArbitrationResult Spu::arbitratePeripheralAccess(
    std::uint8_t id,
    AccessType access,
    BusSecurity security,
    std::uint8_t domain,
    std::uint64_t address,
    std::uint32_t size) {
    ArbitrationResult result;

    auto reject = [&](FaultClass fault, const std::string& detail) -> ArbitrationResult {
        ArbitrationResult rejected;
        rejected.allowed = false;
        rejected.fault = fault;
        ViolationRecord violation;
        violation.source = ViolationSource::Cpu;
        violation.fault = fault;
        violation.address = address;
        violation.size = size;
        violation.access = access;
        violation.security = security;
        violation.domain = domain;
        violation.peripheral_id = id;
        violation.detail = detail;
        rejected.violation = violation;
        appendViolation(violation);
        return rejected;
    };

    if (id >= peripherals_.size()) {
        return reject(FaultClass::PeripheralNotPresent,
                      "peripheral slot is outside the configured table");
    }

    const PeripheralState& peripheral = peripherals_[id];
    if (!peripheral.present) {
        return reject(FaultClass::PeripheralNotPresent,
                      "peripheral PRESENT bit is clear");
    }
    if (access == AccessType::Execute) {
        return reject(FaultClass::PermissionDenied,
                      "peripheral register space does not permit instruction fetch");
    }

    const bool requires_secure =
        peripheral.mapping == SecureMapping::FixedSecure ||
        (peripheral.mapping == SecureMapping::Programmable && peripheral.secure) ||
        (peripheral.mapping == SecureMapping::SplitDomain && peripheral.secure);
    if (requires_secure && security == BusSecurity::NonSecure) {
        return reject(FaultClass::SecureFault,
                      std::string("non-secure access to ") +
                          secureMappingName(peripheral.mapping) + " secure peripheral");
    }

    result.allowed = true;
    return result;
}

ArbitrationResult Spu::arbitrateEasyDma(const EasyDmaTransfer& transfer) {
    ArbitrationResult result;

    auto reject = [&](FaultClass fault,
                      std::uint64_t address,
                      std::uint32_t size,
                      AccessType access,
                      BusSecurity security,
                      const std::string& detail) -> ArbitrationResult {
        result.allowed = false;
        result.fault = fault;
        ViolationRecord violation = makeMemoryViolation(
            ViolationSource::Dma,
            fault,
            address,
            size,
            access,
            security,
            transfer.domain,
            result.blocks,
            transfer.peripheral_id);
        violation.detail = detail;
        result.violation = violation;
        appendViolation(violation);
        return result;
    };

    if (transfer.source.size == 0 || transfer.destination.size == 0) {
        return reject(FaultClass::InvalidTransaction,
                       transfer.source.address,
                       transfer.source.size,
                       transfer.source.required_access,
                       BusSecurity::NonSecure,
                       "EasyDMA endpoints must be non-empty");
    }
    if (transfer.peripheral_id >= peripherals_.size() ||
        !peripherals_[transfer.peripheral_id].present) {
        return reject(FaultClass::PeripheralNotPresent,
                       transfer.source.address,
                       transfer.source.size,
                       transfer.source.required_access,
                       BusSecurity::NonSecure,
                       "EasyDMA owner peripheral is absent");
    }

    const PeripheralState& peripheral = peripherals_[transfer.peripheral_id];
    const BusSecurity dma_security =
        peripheral.secure && peripheral.dma_secure ? BusSecurity::Secure
                                                   : BusSecurity::NonSecure;

    const FaultClass source_fault = checkMemoryRange(
        transfer.source.address,
        transfer.source.size,
        transfer.source.required_access,
        dma_security,
        result.blocks);
    const FaultClass destination_fault = checkMemoryRange(
        transfer.destination.address,
        transfer.destination.size,
        transfer.destination.required_access,
        dma_security,
        result.blocks);

    const FaultClass fault =
        source_fault != FaultClass::None ? source_fault : destination_fault;
    result.fault = fault;
    result.allowed = fault == FaultClass::None;

    if (!result.allowed) {
        const DmaEndpoint& failed_endpoint =
            source_fault != FaultClass::None ? transfer.source : transfer.destination;
        ViolationRecord violation = makeMemoryViolation(
            ViolationSource::Dma,
            fault,
            failed_endpoint.address,
            failed_endpoint.size,
            failed_endpoint.required_access,
            dma_security,
            transfer.domain,
            result.blocks,
            transfer.peripheral_id);
        violation.detail =
            std::string("EasyDMA transfer blocked; owner=") +
            std::to_string(transfer.peripheral_id) + " mapping=" +
            secureMappingName(peripheral.mapping) + " secattr=" +
            (peripheral.secure ? "1" : "0") + " dmasec=" +
            (peripheral.dma_secure ? "1" : "0") + " effective_dma=" +
            busSecurityName(dma_security);
        result.violation = violation;
        appendViolation(violation);
    }

    return result;
}

ArbitrationResult Spu::arbitrateGpioPins(const PinAccessRequest& request) {
    ArbitrationResult result;

    auto reject = [&](FaultClass fault, const std::string& detail) -> ArbitrationResult {
        result.allowed = false;
        result.fault = fault;
        ViolationRecord violation;
        violation.source = ViolationSource::Gpio;
        violation.fault = fault;
        violation.address = request.address;
        violation.size = request.size;
        violation.access = request.access;
        violation.security = request.bus_security;
        violation.domain = request.domain;
        violation.peripheral_id = request.peripheral_id;
        violation.gpio_port = request.port;
        violation.pin_mask = request.pin_mask;
        violation.detail = detail;
        result.violation = violation;
        appendViolation(violation);
        return result;
    };

    if (request.port >= gpio_ports_.size()) {
        return reject(FaultClass::PinAccessDenied,
                      "GPIO port is outside the configured table");
    }
    if (request.pin_mask == 0) {
        result.allowed = true;
        return result;
    }

    const std::uint32_t supported_mask = supportedGpioPinMask();
    if ((request.pin_mask & ~supported_mask) != 0) {
        return reject(FaultClass::InvalidTransaction, "GPIO pin mask contains unsupported pins");
    }

    const GpioPortState& port = gpio_ports_[request.port];
    for (std::uint8_t pin = 0; pin < config_.gpio_pin_count; ++pin) {
        const std::uint32_t pin_bit = 1u << pin;
        if ((request.pin_mask & pin_bit) == 0) {
            continue;
        }

        PinCheck check;
        check.pin = pin;
        check.secure_pin = (port.secure_pin_mask & pin_bit) != 0;
        check.domain = port.pin_domain[pin];
        check.domain_matches = true;
        if (check.secure_pin && request.bus_security == BusSecurity::NonSecure) {
            check.allowed = false;
            check.fault = FaultClass::SecureFault;
        } else {
            check.allowed = true;
            check.fault = FaultClass::None;
        }

        result.pins.push_back(check);
        if (!check.allowed && result.fault == FaultClass::None) {
            result.fault = check.fault;
        }
    }

    result.allowed = result.fault == FaultClass::None;
    if (!result.allowed) {
        return reject(result.fault, "non-secure access to a secure GPIO pin");
    }
    return result;
}

ArbitrationResult Spu::arbitratePeripheralPins(
    std::uint8_t peripheral_id,
    std::uint8_t port_number,
    std::uint32_t pin_mask,
    AccessType access,
    std::uint64_t address) {
    ArbitrationResult result;

    auto reject = [&](FaultClass fault,
                      BusSecurity security,
                      std::uint8_t domain,
                      const std::string& detail) -> ArbitrationResult {
        result.allowed = false;
        result.fault = fault;
        ViolationRecord violation;
        violation.source = ViolationSource::Gpio;
        violation.fault = fault;
        violation.address = address;
        violation.size = 4;
        violation.access = access;
        violation.security = security;
        violation.domain = domain;
        violation.peripheral_id = peripheral_id;
        violation.gpio_port = port_number;
        violation.pin_mask = pin_mask;
        violation.detail = detail;
        result.violation = violation;
        appendViolation(violation);
        return result;
    };

    if (peripheral_id >= peripherals_.size()) {
        return reject(FaultClass::PeripheralNotPresent, BusSecurity::NonSecure, 0,
                      "requesting peripheral is outside the table");
    }
    const PeripheralState& peripheral = peripherals_[peripheral_id];
    if (!peripheral.present) {
        return reject(FaultClass::PeripheralNotPresent, BusSecurity::NonSecure,
                      peripheral.owner_domain, "requesting peripheral is absent");
    }
    if (port_number >= gpio_ports_.size()) {
        return reject(FaultClass::PinAccessDenied,
                      peripheralEffectiveSecurity(peripheral),
                      peripheral.owner_domain,
                      "GPIO port is outside the table");
    }
    if (pin_mask == 0) {
        result.allowed = true;
        return result;
    }
    if ((pin_mask & ~supportedGpioPinMask()) != 0) {
        return reject(FaultClass::InvalidTransaction,
                      peripheralEffectiveSecurity(peripheral),
                      peripheral.owner_domain,
                      "GPIO pin mask contains unsupported pins");
    }

    const GpioPortState& port = gpio_ports_[port_number];
    const bool domain_mode = peripheral.mapping == SecureMapping::SplitDomain;
    const std::uint8_t owner_domain = peripheral.owner_domain;
    BusSecurity master_security = peripheralEffectiveSecurity(peripheral);

    if (domain_mode &&
        (owner_domain == kNoDomain || owner_domain >= external_domains_.size())) {
        return reject(FaultClass::MappingRuleViolation,
                      master_security,
                      owner_domain,
                      "split-domain peripheral has no valid owning domain");
    }
    if (domain_mode) {
        master_security = external_domains_[owner_domain].secure
                              ? BusSecurity::Secure
                              : BusSecurity::NonSecure;
    }

    for (std::uint8_t pin = 0; pin < config_.gpio_pin_count; ++pin) {
        const std::uint32_t pin_bit = 1u << pin;
        if ((pin_mask & pin_bit) == 0) {
            continue;
        }

        PinCheck check;
        check.pin = pin;
        check.secure_pin = (port.secure_pin_mask & pin_bit) != 0;
        check.domain = port.pin_domain[pin];
        check.domain_matches = !domain_mode || check.domain == owner_domain;

        FaultClass pin_fault = FaultClass::None;
        if (domain_mode && !check.domain_matches) {
            pin_fault = FaultClass::PinDomainMismatch;
        }
        if (pin_fault == FaultClass::None && check.secure_pin &&
            master_security == BusSecurity::NonSecure) {
            pin_fault = FaultClass::SecureFault;
        }

        check.allowed = pin_fault == FaultClass::None;
        check.fault = pin_fault;
        result.pins.push_back(check);
        if (pin_fault != FaultClass::None && result.fault == FaultClass::None) {
            result.fault = pin_fault;
        }
    }

    result.allowed = result.fault == FaultClass::None;
    if (!result.allowed) {
        return reject(result.fault,
                      master_security,
                      domain_mode ? owner_domain : 0,
                      domain_mode ? "peripheral domain is not mapped to one or more pins"
                                  : "non-secure peripheral access to a secure GPIO pin");
    }
    return result;
}

}  // namespace gsb::spu

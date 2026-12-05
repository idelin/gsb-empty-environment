#include "gsb/spu/spu.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

using namespace gsb::spu;

namespace {

int g_check_count = 0;
int g_failure_count = 0;
constexpr std::uint32_t kResetProgrammablePeripheralPerm =
    static_cast<std::uint32_t>(SecureMapping::Programmable) << kPeripheralMappingShift;

void reportCheckFailure(const char* expression, const char* file, int line) {
    ++g_failure_count;
    std::cerr << "  CHECK FAILED at " << file << ':' << line << ": " << expression << '\n';
}

#define SPU_CHECK(condition)                                                                      \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        if (!(condition)) {                                                                      \
            reportCheckFailure(#condition, __FILE__, __LINE__);                                  \
        }                                                                                        \
    } while (false)

#define SPU_CHECK_EQ(actual, expected)                                                            \
    do {                                                                                         \
        const auto& spu_actual_value = (actual);                                                 \
        const auto& spu_expected_value = (expected);                                             \
        ++g_check_count;                                                                         \
        if (!(spu_actual_value == spu_expected_value)) {                                         \
            ++g_failure_count;                                                                   \
            std::cerr << "  CHECK_EQ FAILED at " << __FILE__ << ':' << __LINE__ << ": " << #actual \
                      << " != " << #expected << '\n';                                             \
        }                                                                                        \
    } while (false)

struct TestCase {
    const char* name;
    void (*function)();
};

void test_locked_entries_reject_rewrites_and_hard_reset() {
    Spu spu;

    const std::uint32_t locked_flash_perm =
        kRegionReadBit | kRegionWriteBit | kRegionExecuteBit |
        kRegionSecureBit | kRegionLockBit;
    RegisterWriteResult flash_write = spu.writeFlashRegionPerm(0, locked_flash_perm);
    SPU_CHECK_EQ(flash_write.status, WriteStatus::Accepted);
    SPU_CHECK(flash_write.changed);
    SPU_CHECK(spu.flashRegion(0) != nullptr);
    SPU_CHECK(spu.flashRegion(0)->locked);

    RegisterWriteResult flash_rewrite =
        spu.writeFlashRegionPerm(0, kRegionReadBit | kRegionWriteBit);
    SPU_CHECK_EQ(flash_rewrite.status, WriteStatus::Locked);
    SPU_CHECK_EQ(flash_rewrite.current_perm, locked_flash_perm);
    SPU_CHECK_EQ(spu.flashRegionPerm(0), locked_flash_perm);

    RegisterWriteResult flash_unlock_attempt = spu.writeFlashRegionPerm(
        0, kRegionReadBit | kRegionWriteBit | kRegionExecuteBit | kRegionSecureBit);
    SPU_CHECK_EQ(flash_unlock_attempt.status, WriteStatus::Locked);
    SPU_CHECK_EQ(spu.flashRegionPerm(0), locked_flash_perm);

    const std::uint32_t locked_ram_perm = kRegionReadBit | kRegionWriteBit | kRegionLockBit;
    SPU_CHECK_EQ(spu.writeRamRegionPerm(7, locked_ram_perm).status, WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(7, 0U).status, WriteStatus::Locked);
    SPU_CHECK_EQ(spu.ramRegionPerm(7), locked_ram_perm);

    const std::uint8_t locked_peripheral_id = 0x10;
    const std::uint32_t locked_peripheral_perm =
        kPeripheralPresentBit | kPeripheralLockBit |
        (static_cast<std::uint32_t>(SecureMapping::Programmable) << kPeripheralMappingShift);
    SPU_CHECK_EQ(spu.writePeripheralPerm(locked_peripheral_id, locked_peripheral_perm).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writePeripheralPerm(locked_peripheral_id, kPeripheralPresentBit).status,
                 WriteStatus::Locked);
    SPU_CHECK_EQ(spu.peripheralPerm(locked_peripheral_id), locked_peripheral_perm);

    SPU_CHECK_EQ(spu.writeExternalDomainPerm(
                     0, kExternalDomainSecureBit | kExternalDomainLockBit)
                     .status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeExternalDomainPerm(0, 0U).status, WriteStatus::Locked);

    SPU_CHECK_EQ(spu.configureGpioPort(0, 0x0000FFFFU, true), WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.configureGpioPort(0, 0U, false), WriteStatus::Locked);
    SPU_CHECK_EQ(spu.writeGpioPortPerm(0, 0U).status, WriteStatus::Locked);

    const std::uint64_t reset_count_before = spu.resetCount();
    spu.hardReset();
    SPU_CHECK_EQ(spu.resetCount(), reset_count_before + 1U);
    SPU_CHECK_EQ(spu.flashRegionPerm(0), 0U);
    SPU_CHECK_EQ(spu.ramRegionPerm(7), 0U);
    SPU_CHECK_EQ(spu.peripheralPerm(locked_peripheral_id),
                 kResetProgrammablePeripheralPerm);
    SPU_CHECK_EQ(spu.externalDomainPerm(0), 0U);
    SPU_CHECK_EQ(spu.gpioPortPerm(0), 0U);
    SPU_CHECK_EQ(spu.violationCount(), 0U);
    SPU_CHECK_EQ(spu.secureFaultCount(), 0U);

    SPU_CHECK_EQ(spu.writeFlashRegionPerm(0, kRegionReadBit | kRegionWriteBit).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writePeripheralPerm(locked_peripheral_id, kPeripheralPresentBit).status,
                 WriteStatus::Accepted);
}

void test_secure_memory_triggers_recorded_secfault() {
    Spu spu;
    const std::uint64_t secure_address =
        spu.config().flash_base + 5U * kFlashRegionSizeBytes + 0x123U;
    const std::uint32_t secure_flash_perm =
        kRegionReadBit | kRegionExecuteBit | kRegionSecureBit;

    SPU_CHECK_EQ(spu.writeFlashRegionPerm(5, secure_flash_perm).status, WriteStatus::Accepted);

    CpuTransaction non_secure_read;
    non_secure_read.address = secure_address;
    non_secure_read.size = 4;
    non_secure_read.access = AccessType::Read;
    non_secure_read.bus_security = BusSecurity::NonSecure;
    non_secure_read.domain = 11;

    ArbitrationResult denied = spu.arbitrateCpu(non_secure_read);
    SPU_CHECK(!denied.allowed);
    SPU_CHECK_EQ(denied.fault, FaultClass::SecureFault);
    SPU_CHECK(denied.violation.has_value());

    const ViolationRecord& violation = *denied.violation;
    SPU_CHECK_EQ(violation.source, ViolationSource::Cpu);
    SPU_CHECK_EQ(violation.fault, FaultClass::SecureFault);
    SPU_CHECK_EQ(violation.address, secure_address);
    SPU_CHECK_EQ(violation.size, 4U);
    SPU_CHECK_EQ(violation.access, AccessType::Read);
    SPU_CHECK_EQ(violation.security, BusSecurity::NonSecure);
}

void test_cross_block_unaligned_ram_access_is_split() {
    Spu spu;
    SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit | kRegionWriteBit).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionReadBit | kRegionWriteBit).status,
                 WriteStatus::Accepted);

    const std::uint64_t ram_base = spu.config().ram_base;
    const std::uint64_t boundary = ram_base + kRamRegionSizeBytes;
    const std::uint64_t unaligned_address = boundary - 2U;

    CpuTransaction read_transaction;
    read_transaction.address = unaligned_address;
    read_transaction.size = 4;
    read_transaction.access = AccessType::Read;
    read_transaction.bus_security = BusSecurity::NonSecure;
    read_transaction.domain = 7;

    ArbitrationResult read_result = spu.arbitrateCpu(read_transaction);
    SPU_CHECK(read_result.allowed);
    SPU_CHECK_EQ(read_result.blocks.size(), 2U);
    SPU_CHECK_EQ(read_result.blocks[0].kind, BlockKind::Ram);
    SPU_CHECK_EQ(read_result.blocks[0].index, 0U);
    SPU_CHECK_EQ(read_result.blocks[0].block_start, ram_base);
    SPU_CHECK_EQ(read_result.blocks[0].chunk_start, unaligned_address);
    SPU_CHECK_EQ(read_result.blocks[0].chunk_size, 2U);
    SPU_CHECK_EQ(read_result.blocks[1].index, 1U);
    SPU_CHECK_EQ(read_result.blocks[1].block_start, boundary);
    SPU_CHECK_EQ(read_result.blocks[1].chunk_start, boundary);
    SPU_CHECK_EQ(read_result.blocks[1].chunk_size, 2U);
    SPU_CHECK(read_result.blocks[0].allowed);
    SPU_CHECK(read_result.blocks[1].allowed);

    CpuTransaction write_transaction = read_transaction;
    write_transaction.access = AccessType::Write;
    ArbitrationResult write_result = spu.arbitrateCpu(write_transaction);
    SPU_CHECK(write_result.allowed);
    SPU_CHECK_EQ(write_result.blocks.size(), 2U);

    SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionWriteBit).status, WriteStatus::Accepted);
    ArbitrationResult missing_read = spu.arbitrateCpu(read_transaction);
    SPU_CHECK(!missing_read.allowed);
    SPU_CHECK_EQ(missing_read.fault, FaultClass::PermissionDenied);
    SPU_CHECK_EQ(missing_read.blocks.size(), 2U);
    SPU_CHECK(missing_read.blocks[0].allowed);
    SPU_CHECK(!missing_read.blocks[1].allowed);
    SPU_CHECK_EQ(missing_read.blocks[1].fault, FaultClass::PermissionDenied);
    SPU_CHECK(missing_read.violation.has_value());
    SPU_CHECK_EQ(missing_read.violation->address, unaligned_address);
    SPU_CHECK_EQ(missing_read.violation->domain, 7U);
    SPU_CHECK_EQ(missing_read.violation->access, AccessType::Read);

    SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionReadBit | kRegionSecureBit).status,
                 WriteStatus::Accepted);
    ArbitrationResult secure_cross = spu.arbitrateCpu(read_transaction);
    SPU_CHECK(!secure_cross.allowed);
    SPU_CHECK_EQ(secure_cross.fault, FaultClass::SecureFault);
    SPU_CHECK(secure_cross.blocks[0].allowed);
    SPU_CHECK(!secure_cross.blocks[1].allowed);
    SPU_CHECK(secure_cross.blocks[1].secure_block);
    SPU_CHECK_EQ(secure_cross.violation->fault, FaultClass::SecureFault);

    CpuTransaction secure_transaction = read_transaction;
    secure_transaction.bus_security = BusSecurity::Secure;
    SPU_CHECK(spu.arbitrateCpu(secure_transaction).allowed);
}

void test_fixed_mapping_peripheral_security_is_immutable() {
    Spu spu;

    const std::uint8_t fixed_secure_id = 0x20;
    const std::uint32_t fixed_secure_perm =
        kPeripheralSecureBit | kPeripheralPresentBit |
        (static_cast<std::uint32_t>(SecureMapping::FixedSecure) << kPeripheralMappingShift);
    SPU_CHECK_EQ(spu.writePeripheralPerm(fixed_secure_id, fixed_secure_perm).status,
                 WriteStatus::Accepted);

    const PeripheralState* fixed_secure = spu.peripheral(fixed_secure_id);
    SPU_CHECK(fixed_secure != nullptr);
    SPU_CHECK_EQ(fixed_secure->mapping, SecureMapping::FixedSecure);
    SPU_CHECK(fixed_secure->secure);
    SPU_CHECK(fixed_secure->present);

    const std::uint32_t downgrade_perm = fixed_secure_perm & ~kPeripheralSecureBit;
    RegisterWriteResult downgrade =
        spu.writePeripheralPerm(fixed_secure_id, downgrade_perm);
    SPU_CHECK_EQ(downgrade.status, WriteStatus::ImmutableSecurityAttribute);
    SPU_CHECK_EQ(spu.peripheralPerm(fixed_secure_id), fixed_secure_perm);

    const std::uint32_t atomic_mapping_escape_perm =
        kPeripheralPresentBit |
        (static_cast<std::uint32_t>(SecureMapping::Programmable) << kPeripheralMappingShift);
    RegisterWriteResult atomic_escape =
        spu.writePeripheralPerm(fixed_secure_id, atomic_mapping_escape_perm);
    SPU_CHECK_EQ(atomic_escape.status, WriteStatus::ImmutableSecurityAttribute);
    SPU_CHECK_EQ(spu.peripheralPerm(fixed_secure_id), fixed_secure_perm);

    const std::uint64_t peripheral_address =
        0x40000000ULL + static_cast<std::uint64_t>(fixed_secure_id) * 0x1000ULL;

    CpuTransaction non_secure_peripheral_read;
    non_secure_peripheral_read.address = peripheral_address;
    non_secure_peripheral_read.size = 4;
    non_secure_peripheral_read.access = AccessType::Read;
    non_secure_peripheral_read.bus_security = BusSecurity::NonSecure;
    non_secure_peripheral_read.domain = 4;
    non_secure_peripheral_read.peripheral_id = fixed_secure_id;

    ArbitrationResult denied = spu.arbitrateCpu(non_secure_peripheral_read);
    SPU_CHECK(!denied.allowed);
    SPU_CHECK_EQ(denied.fault, FaultClass::SecureFault);
    SPU_CHECK(denied.violation.has_value());
    SPU_CHECK_EQ(denied.violation->source, ViolationSource::Cpu);
    SPU_CHECK_EQ(denied.violation->peripheral_id.value(), fixed_secure_id);
    SPU_CHECK_EQ(denied.violation->address, peripheral_address);
    SPU_CHECK_EQ(denied.violation->domain, 4U);

    CpuTransaction secure_peripheral_read = non_secure_peripheral_read;
    secure_peripheral_read.bus_security = BusSecurity::Secure;
    SPU_CHECK(spu.arbitrateCpu(secure_peripheral_read).allowed);

    const std::uint8_t fixed_non_secure_id = 0x21;
    const std::uint32_t fixed_non_secure_perm = kPeripheralPresentBit;
    SPU_CHECK_EQ(spu.writePeripheralPerm(fixed_non_secure_id, fixed_non_secure_perm).status,
                 WriteStatus::Accepted);
    RegisterWriteResult upgrade = spu.writePeripheralPerm(
        fixed_non_secure_id, kPeripheralPresentBit | kPeripheralSecureBit);
    SPU_CHECK_EQ(upgrade.status, WriteStatus::ImmutableSecurityAttribute);
    SPU_CHECK_EQ(spu.peripheralPerm(fixed_non_secure_id), fixed_non_secure_perm);

    CpuTransaction fixed_non_secure_read;
    fixed_non_secure_read.peripheral_id = fixed_non_secure_id;
    fixed_non_secure_read.bus_security = BusSecurity::NonSecure;
    fixed_non_secure_read.access = AccessType::Read;
    SPU_CHECK(spu.arbitrateCpu(fixed_non_secure_read).allowed);

    const std::uint8_t programmable_id = 0x22;
    const std::uint32_t programmable_secure_perm =
        kPeripheralSecureBit | kPeripheralPresentBit |
        (static_cast<std::uint32_t>(SecureMapping::Programmable) << kPeripheralMappingShift);
    SPU_CHECK_EQ(spu.writePeripheralPerm(programmable_id, programmable_secure_perm).status,
                 WriteStatus::Accepted);
    CpuTransaction programmable_read;
    programmable_read.peripheral_id = programmable_id;
    programmable_read.bus_security = BusSecurity::NonSecure;
    SPU_CHECK(!spu.arbitrateCpu(programmable_read).allowed);

    const std::uint32_t programmable_non_secure_perm =
        kPeripheralPresentBit |
        (static_cast<std::uint32_t>(SecureMapping::Programmable) << kPeripheralMappingShift);
    SPU_CHECK_EQ(spu.writePeripheralPerm(programmable_id, programmable_non_secure_perm).status,
                 WriteStatus::Accepted);
    SPU_CHECK(spu.arbitrateCpu(programmable_read).allowed);

    CpuTransaction absent_read;
    absent_read.peripheral_id = 0x23;
    absent_read.bus_security = BusSecurity::NonSecure;
    ArbitrationResult absent_result = spu.arbitrateCpu(absent_read);
    SPU_CHECK(!absent_result.allowed);
    SPU_CHECK_EQ(absent_result.fault, FaultClass::PeripheralNotPresent);
}

void test_easydma_blocks_entire_cross_block_transfer() {
    Spu spu;
    const std::uint8_t dma_peripheral_id = 0x30;
    SPU_CHECK_EQ(spu.writePeripheralPerm(dma_peripheral_id, kPeripheralPresentBit).status,
                 WriteStatus::Accepted);

    const std::uint64_t ram_base = spu.config().ram_base;
    SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit).status, WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionReadBit).status, WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(2, kRegionReadBit | kRegionWriteBit | kRegionSecureBit)
                     .status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(3, kRegionReadBit | kRegionWriteBit).status,
                 WriteStatus::Accepted);

    const std::uint64_t source_address = ram_base + kRamRegionSizeBytes - 4U;
    const std::uint64_t destination_address =
        ram_base + 3U * kRamRegionSizeBytes - 2U;

    EasyDmaTransfer transfer;
    transfer.peripheral_id = dma_peripheral_id;
    transfer.domain = 5;
    transfer.source = DmaEndpoint{source_address, 8U, AccessType::Read};
    transfer.destination = DmaEndpoint{destination_address, 4U, AccessType::Write};

    ArbitrationResult secure_blocked = spu.arbitrateEasyDma(transfer);
    SPU_CHECK(!secure_blocked.allowed);
    SPU_CHECK_EQ(secure_blocked.fault, FaultClass::SecureFault);
    SPU_CHECK_EQ(secure_blocked.blocks.size(), 4U);
    SPU_CHECK(secure_blocked.violation.has_value());
    SPU_CHECK_EQ(secure_blocked.violation->source, ViolationSource::Dma);
    SPU_CHECK_EQ(secure_blocked.violation->fault, FaultClass::SecureFault);
    SPU_CHECK_EQ(secure_blocked.violation->domain, 5U);
    SPU_CHECK_EQ(secure_blocked.violation->peripheral_id.value(), dma_peripheral_id);
    SPU_CHECK_EQ(secure_blocked.violation->address, destination_address);
    SPU_CHECK_EQ(secure_blocked.violation->access, AccessType::Write);

    SPU_CHECK_EQ(spu.writeRamRegionPerm(2, kRegionReadBit).status, WriteStatus::Accepted);
    ArbitrationResult permission_blocked = spu.arbitrateEasyDma(transfer);
    SPU_CHECK(!permission_blocked.allowed);
    SPU_CHECK_EQ(permission_blocked.fault, FaultClass::PermissionDenied);
    SPU_CHECK_EQ(permission_blocked.blocks.size(), 4U);
    SPU_CHECK_EQ(permission_blocked.violation->address, destination_address);

    SPU_CHECK_EQ(spu.writeRamRegionPerm(2, kRegionReadBit | kRegionWriteBit).status,
                 WriteStatus::Accepted);
    ArbitrationResult fully_allowed = spu.arbitrateEasyDma(transfer);
    SPU_CHECK(fully_allowed.allowed);
    SPU_CHECK_EQ(fully_allowed.blocks.size(), 4U);
    SPU_CHECK(!fully_allowed.violation.has_value());

    SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionReadBit | kRegionSecureBit).status,
                 WriteStatus::Accepted);
    ArbitrationResult source_secure_blocked = spu.arbitrateEasyDma(transfer);
    SPU_CHECK(!source_secure_blocked.allowed);
    SPU_CHECK_EQ(source_secure_blocked.fault, FaultClass::SecureFault);
    SPU_CHECK_EQ(source_secure_blocked.violation->address, source_address);
    SPU_CHECK_EQ(source_secure_blocked.violation->access, AccessType::Read);
    SPU_CHECK_EQ(source_secure_blocked.blocks.size(), 4U);
}

void test_dma_security_bits_and_flash_boundaries() {
    {
        Spu spu;
        const std::uint8_t id = 0x31;
        const std::uint32_t perm = kPeripheralSecureBit | kPeripheralPresentBit |
                                   (static_cast<std::uint32_t>(SecureMapping::Programmable)
                                    << kPeripheralMappingShift);
        SPU_CHECK_EQ(spu.writePeripheralPerm(id, perm).status, WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit | kRegionWriteBit | kRegionSecureBit)
                         .status,
                     WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionReadBit).status, WriteStatus::Accepted);

        EasyDmaTransfer transfer;
        transfer.peripheral_id = id;
        transfer.source = DmaEndpoint{spu.config().ram_base + kRamRegionSizeBytes, 4U,
                                      AccessType::Read};
        transfer.destination = DmaEndpoint{spu.config().ram_base, 4U, AccessType::Write};
        ArbitrationResult result = spu.arbitrateEasyDma(transfer);
        SPU_CHECK(!result.allowed);
        SPU_CHECK_EQ(result.fault, FaultClass::SecureFault);
    }

    {
        Spu spu;
        const std::uint8_t id = 0x32;
        const std::uint32_t perm = kPeripheralPresentBit | kPeripheralDmaSecureBit;
        SPU_CHECK_EQ(spu.writePeripheralPerm(id, perm).status, WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit | kRegionWriteBit | kRegionSecureBit)
                         .status,
                     WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionReadBit).status, WriteStatus::Accepted);

        EasyDmaTransfer transfer;
        transfer.peripheral_id = id;
        transfer.source = DmaEndpoint{spu.config().ram_base + kRamRegionSizeBytes, 4U,
                                      AccessType::Read};
        transfer.destination = DmaEndpoint{spu.config().ram_base, 4U, AccessType::Write};
        ArbitrationResult result = spu.arbitrateEasyDma(transfer);
        SPU_CHECK(!result.allowed);
        SPU_CHECK_EQ(result.fault, FaultClass::SecureFault);
    }

    {
        Spu spu;
        const std::uint8_t id = 0x33;
        const std::uint32_t perm = kPeripheralSecureBit | kPeripheralDmaSecureBit |
                                   kPeripheralPresentBit |
                                   (static_cast<std::uint32_t>(SecureMapping::Programmable)
                                    << kPeripheralMappingShift);
        SPU_CHECK_EQ(spu.writePeripheralPerm(id, perm).status, WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit | kRegionSecureBit).status,
                     WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(1, kRegionWriteBit | kRegionSecureBit).status,
                     WriteStatus::Accepted);

        EasyDmaTransfer transfer;
        transfer.peripheral_id = id;
        transfer.source = DmaEndpoint{spu.config().ram_base, 4U, AccessType::Read};
        transfer.destination = DmaEndpoint{spu.config().ram_base + kRamRegionSizeBytes, 4U,
                                            AccessType::Write};
        ArbitrationResult result = spu.arbitrateEasyDma(transfer);
        SPU_CHECK(result.allowed);
        SPU_CHECK_EQ(result.blocks.size(), 2U);
    }

    {
        Spu spu;
        const std::uint8_t id = 0x34;
        SPU_CHECK_EQ(spu.writePeripheralPerm(id, kPeripheralPresentBit).status,
                     WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit).status, WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeFlashRegionPerm(0, kRegionReadBit | kRegionWriteBit).status,
                     WriteStatus::Accepted);
        SPU_CHECK_EQ(spu.writeFlashRegionPerm(1, kRegionWriteBit | kRegionSecureBit).status,
                     WriteStatus::Accepted);

        const std::uint64_t flash_cross_address =
            spu.config().flash_base + kFlashRegionSizeBytes - 2U;
        EasyDmaTransfer transfer;
        transfer.peripheral_id = id;
        transfer.source = DmaEndpoint{spu.config().ram_base, 4U, AccessType::Read};
        transfer.destination =
            DmaEndpoint{flash_cross_address, 4U, AccessType::Write};
        ArbitrationResult result = spu.arbitrateEasyDma(transfer);
        SPU_CHECK(!result.allowed);
        SPU_CHECK_EQ(result.fault, FaultClass::SecureFault);
        SPU_CHECK_EQ(result.blocks.size(), 3U);
        SPU_CHECK_EQ(result.blocks[1].kind, BlockKind::Flash);
        SPU_CHECK_EQ(result.blocks[1].index, 0U);
        SPU_CHECK_EQ(result.blocks[2].kind, BlockKind::Flash);
        SPU_CHECK_EQ(result.blocks[2].index, 1U);
        SPU_CHECK(result.blocks[2].secure_block);
    }
}

void test_split_domain_pin_mapping() {
    Spu spu;
    const std::uint8_t owner_id = 0x40;
    const std::uint32_t split_domain_perm =
        kPeripheralPresentBit |
        (static_cast<std::uint32_t>(SecureMapping::SplitDomain) << kPeripheralMappingShift);

    SPU_CHECK_EQ(spu.writePeripheralPerm(owner_id, split_domain_perm).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.assignPeripheralDomain(owner_id, 2U), WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.setGpioPinDomain(0, 5U, 2U), WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.setGpioPinDomain(0, 6U, 2U), WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.setGpioPinDomain(0, 7U, 1U), WriteStatus::Accepted);

    const std::uint32_t owned_pin_mask = (1U << 5) | (1U << 6);
    ArbitrationResult owned = spu.arbitratePeripheralPins(
        owner_id, 0, owned_pin_mask, AccessType::Read, 0x40000000ULL);
    SPU_CHECK(owned.allowed);
    SPU_CHECK_EQ(owned.pins.size(), 2U);
    SPU_CHECK(owned.pins[0].domain_matches);
    SPU_CHECK(owned.pins[1].domain_matches);

    const std::uint32_t mixed_pin_mask = owned_pin_mask | (1U << 7);
    ArbitrationResult mixed = spu.arbitratePeripheralPins(
        owner_id, 0, mixed_pin_mask, AccessType::Write, 0x40000014ULL);
    SPU_CHECK(!mixed.allowed);
    SPU_CHECK_EQ(mixed.fault, FaultClass::PinDomainMismatch);
    SPU_CHECK_EQ(mixed.pins.size(), 3U);
    SPU_CHECK(mixed.pins[0].allowed);
    SPU_CHECK(mixed.pins[1].allowed);
    SPU_CHECK(!mixed.pins[2].allowed);
    SPU_CHECK(!mixed.pins[2].domain_matches);
    SPU_CHECK(mixed.violation.has_value());
    SPU_CHECK_EQ(mixed.violation->domain, 2U);
    SPU_CHECK_EQ(mixed.violation->peripheral_id.value(), owner_id);
    SPU_CHECK_EQ(mixed.violation->gpio_port, 0U);
    SPU_CHECK_EQ(mixed.violation->pin_mask, mixed_pin_mask);

    ArbitrationResult unmapped_pin =
        spu.arbitratePeripheralPins(owner_id, 0, 1U << 0, AccessType::Read);
    SPU_CHECK(!unmapped_pin.allowed);
    SPU_CHECK_EQ(unmapped_pin.fault, FaultClass::PinDomainMismatch);

    Spu unassigned_spu;
    const std::uint8_t unassigned_id = 0x41;
    SPU_CHECK_EQ(unassigned_spu.writePeripheralPerm(unassigned_id, split_domain_perm).status,
                 WriteStatus::Accepted);
    ArbitrationResult no_domain =
        unassigned_spu.arbitratePeripheralPins(unassigned_id, 0, 1U << 0);
    SPU_CHECK(!no_domain.allowed);
    SPU_CHECK_EQ(no_domain.fault, FaultClass::MappingRuleViolation);

    Spu gpio_spu;
    SPU_CHECK_EQ(gpio_spu.configureGpioPort(0, 1U << 10, false), WriteStatus::Accepted);
    PinAccessRequest pin_request;
    pin_request.port = 0;
    pin_request.pin_mask = 1U << 10;
    pin_request.access = AccessType::Read;
    pin_request.bus_security = BusSecurity::NonSecure;
    pin_request.domain = 9;
    pin_request.address = 0x40000000ULL;
    ArbitrationResult secure_pin_denied = gpio_spu.arbitrateGpioPins(pin_request);
    SPU_CHECK(!secure_pin_denied.allowed);
    SPU_CHECK_EQ(secure_pin_denied.fault, FaultClass::SecureFault);
    SPU_CHECK_EQ(secure_pin_denied.violation->source, ViolationSource::Gpio);
    SPU_CHECK_EQ(secure_pin_denied.violation->domain, 9U);

    pin_request.bus_security = BusSecurity::Secure;
    SPU_CHECK(gpio_spu.arbitrateGpioPins(pin_request).allowed);

    Spu secure_domain_spu;
    const std::uint8_t secure_domain_owner = 0x42;
    SPU_CHECK_EQ(secure_domain_spu.writePeripheralPerm(secure_domain_owner, split_domain_perm)
                     .status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(secure_domain_spu.assignPeripheralDomain(secure_domain_owner, 1U),
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(secure_domain_spu.writeExternalDomainPerm(1, kExternalDomainSecureBit).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(secure_domain_spu.setGpioPinDomain(0, 3U, 1U), WriteStatus::Accepted);
    SPU_CHECK_EQ(secure_domain_spu.configureGpioPort(0, 1U << 3, false), WriteStatus::Accepted);
    SPU_CHECK(secure_domain_spu.arbitratePeripheralPins(
                  secure_domain_owner, 0, 1U << 3, AccessType::Read)
                  .allowed);

    Spu non_secure_domain_spu;
    const std::uint8_t non_secure_domain_owner = 0x43;
    SPU_CHECK_EQ(
        non_secure_domain_spu.writePeripheralPerm(non_secure_domain_owner, split_domain_perm)
            .status,
        WriteStatus::Accepted);
    SPU_CHECK_EQ(non_secure_domain_spu.assignPeripheralDomain(non_secure_domain_owner, 2U),
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(non_secure_domain_spu.setGpioPinDomain(0, 4U, 2U), WriteStatus::Accepted);
    SPU_CHECK_EQ(non_secure_domain_spu.configureGpioPort(0, 1U << 4, false),
                 WriteStatus::Accepted);
    ArbitrationResult domain_secure_pin = non_secure_domain_spu.arbitratePeripheralPins(
        non_secure_domain_owner, 0, 1U << 4, AccessType::Read);
    SPU_CHECK(!domain_secure_pin.allowed);
    SPU_CHECK_EQ(domain_secure_pin.fault, FaultClass::SecureFault);
}

void test_external_domain_security_attribute_drives_bus_state() {
    Spu spu;
    SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionReadBit | kRegionSecureBit).status,
                 WriteStatus::Accepted);

    CpuTransaction transaction;
    transaction.address = spu.config().ram_base;
    transaction.size = 4;
    transaction.access = AccessType::Read;
    transaction.bus_security = BusSecurity::NonSecure;

    SPU_CHECK_EQ(spu.writeExternalDomainPerm(0, kExternalDomainSecureBit).status,
                 WriteStatus::Accepted);
    ArbitrationResult secure_domain = spu.arbitrateExternalDomain(0, transaction);
    SPU_CHECK(secure_domain.allowed);

    SPU_CHECK_EQ(spu.writeExternalDomainPerm(0, 0U).status, WriteStatus::Accepted);
    ArbitrationResult non_secure_domain = spu.arbitrateExternalDomain(0, transaction);
    SPU_CHECK(!non_secure_domain.allowed);
    SPU_CHECK_EQ(non_secure_domain.fault, FaultClass::SecureFault);
    SPU_CHECK(non_secure_domain.violation.has_value());
    SPU_CHECK_EQ(non_secure_domain.violation->domain, 0U);
    SPU_CHECK_EQ(non_secure_domain.violation->security, BusSecurity::NonSecure);

    ArbitrationResult unknown_domain = spu.arbitrateExternalDomain(9, transaction);
    SPU_CHECK(!unknown_domain.allowed);
    SPU_CHECK_EQ(unknown_domain.fault, FaultClass::MappingRuleViolation);
}

void test_hard_reset_clears_protection_state_and_audit_log() {
    Spu spu;
    SPU_CHECK_EQ(spu.writeFlashRegionPerm(
                     0, kRegionReadBit | kRegionSecureBit | kRegionLockBit)
                     .status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(0, kRegionWriteBit | kRegionLockBit).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writePeripheralPerm(1, kPeripheralPresentBit | kPeripheralLockBit).status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.writeExternalDomainPerm(
                     0, kExternalDomainSecureBit | kExternalDomainLockBit)
                     .status,
                 WriteStatus::Accepted);
    SPU_CHECK_EQ(spu.configureGpioPort(0, 1U, true), WriteStatus::Accepted);

    CpuTransaction violating_transaction;
    violating_transaction.address = spu.config().flash_base;
    violating_transaction.size = 1;
    violating_transaction.access = AccessType::Read;
    violating_transaction.bus_security = BusSecurity::NonSecure;
    violating_transaction.domain = 0;
    SPU_CHECK(!spu.arbitrateCpu(violating_transaction).allowed);
    SPU_CHECK(spu.violationCount() > 0U);
    SPU_CHECK(spu.secureFaultCount() > 0U);

    spu.hardReset();

    SPU_CHECK_EQ(spu.flashRegionPerm(0), 0U);
    SPU_CHECK_EQ(spu.ramRegionPerm(0), 0U);
    SPU_CHECK_EQ(spu.peripheralPerm(1), kResetProgrammablePeripheralPerm);
    SPU_CHECK_EQ(spu.externalDomainPerm(0), 0U);
    SPU_CHECK_EQ(spu.gpioPortPerm(0), 0U);
    SPU_CHECK(spu.gpioPort(0) != nullptr);
    SPU_CHECK_EQ(spu.gpioPort(0)->pin_domain[0], kNoDomain);
    SPU_CHECK_EQ(spu.violationCount(), 0U);
    SPU_CHECK_EQ(spu.secureFaultCount(), 0U);

    SPU_CHECK_EQ(spu.writeFlashRegionPerm(0, kRegionReadBit).status, WriteStatus::Accepted);
    CpuTransaction after_reset;
    after_reset.address = spu.config().flash_base;
    after_reset.size = 1;
    after_reset.access = AccessType::Read;
    after_reset.bus_security = BusSecurity::NonSecure;
    SPU_CHECK(spu.arbitrateCpu(after_reset).allowed);
}

void test_configuration_validation() {
    Spu spu;
    SPU_CHECK_EQ(spu.writeFlashRegionPerm(100000U, 0U).status, WriteStatus::OutOfRange);
    SPU_CHECK_EQ(spu.writeFlashRegionPerm(0, 0x100U).status, WriteStatus::ReservedBits);
    SPU_CHECK_EQ(spu.writeRamRegionPerm(0, 0x20U).status, WriteStatus::ReservedBits);
    SPU_CHECK_EQ(spu.writePeripheralPerm(0, 0x100U).status, WriteStatus::ReservedBits);
    SPU_CHECK_EQ(spu.writeExternalDomainPerm(0, 0x4U).status, WriteStatus::ReservedBits);
    SPU_CHECK_EQ(spu.writeGpioPortPerm(0, 0x80000000U).status, WriteStatus::Accepted);

    SpuConfig small_config;
    small_config.peripheral_count = 2;
    small_config.external_domain_count = 1;
    Spu small_spu(small_config);
    SPU_CHECK_EQ(small_spu.writePeripheralPerm(2, kPeripheralPresentBit).status,
                 WriteStatus::OutOfRange);
    SPU_CHECK_EQ(small_spu.assignPeripheralDomain(0, 1U), WriteStatus::OutOfRange);
}

}  // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"locked register protection and hard reset",
         test_locked_entries_reject_rewrites_and_hard_reset},
        {"secure memory SecFault audit record",
         test_secure_memory_triggers_recorded_secfault},
        {"unaligned cross-block RAM splitting",
         test_cross_block_unaligned_ram_access_is_split},
        {"fixed peripheral mapping immutability",
         test_fixed_mapping_peripheral_security_is_immutable},
        {"EasyDMA cross-block security blocking",
         test_easydma_blocks_entire_cross_block_transfer},
        {"DMA security bits and 32 KiB Flash boundaries",
         test_dma_security_bits_and_flash_boundaries},
        {"split-domain GPIO pin sets",
         test_split_domain_pin_mapping},
        {"external domain security attributes",
         test_external_domain_security_attribute_drives_bus_state},
        {"hard reset state recovery",
         test_hard_reset_clears_protection_state_and_audit_log},
        {"configuration and reserved-bit validation",
         test_configuration_validation},
    };

    for (const TestCase& test : tests) {
        const int checks_before = g_check_count;
        const int failures_before = g_failure_count;
        std::cout << "[ RUN  ] " << test.name << '\n';
        test.function();
        const int checks_run = g_check_count - checks_before;
        const int failures_run = g_failure_count - failures_before;
        if (failures_run == 0) {
            std::cout << "[  OK  ] " << test.name << " (" << checks_run << " checks)\n";
        } else {
            std::cout << "[ FAIL ] " << test.name << " (" << failures_run
                      << " failed checks)\n";
        }
    }

    std::cout << "\nSPU tests: " << g_check_count << " checks, " << g_failure_count
              << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}

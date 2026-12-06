#include "pic32mz/sba.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pic32mz::sba;

namespace {

int g_check_failures = 0;

void checkTrue(bool condition, const char* expression,
               const char* file, int line) {
    if (!condition) {
        std::printf("FAIL %s:%d: CHECK(%s)\n", file, line, expression);
        ++g_check_failures;
    }
}

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected,
                 const char* actual_expression,
                 const char* expected_expression,
                 const char* file, int line) {
    if (!(actual == expected)) {
        std::printf("FAIL %s:%d: CHECK_EQ(%s, %s): %lld != %lld\n",
                    file, line, actual_expression, expected_expression,
                    static_cast<long long>(actual),
                    static_cast<long long>(expected));
        ++g_check_failures;
    }
}

#define CHECK(condition) \
    checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
    checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

constexpr InitiatorId kCpuId = 0x00;
constexpr InitiatorId kDmaId = 0x05;
constexpr InitiatorId kCryptoId = 0x0E;

RegionConfig makeRegion(uint32_t base, uint8_t size_code,
                        uint8_t read_mask, uint8_t write_mask,
                        bool locked = false) {
    return RegionConfig{base, size_code, read_mask, write_mask, locked};
}

Transaction makeTransaction(InitiatorId initiator, uint32_t address,
                            uint32_t length, AccessKind access,
                            uint8_t self_reported_group = 0xFF) {
    Transaction transaction{};
    transaction.initiator_id = initiator;
    transaction.address = address;
    transaction.length = length;
    transaction.access = access;
    transaction.self_reported_group = self_reported_group;
    return transaction;
}

struct MemoryImage {
    std::vector<uint8_t> data;

    explicit MemoryImage(std::size_t size, uint8_t fill = 0xA5)
        : data(size, fill) {}

    uint8_t& at(uint64_t address) {
        return data[static_cast<std::size_t>(address & (data.size() - 1))];
    }

    bool allSentinel(uint64_t begin, uint32_t length, uint8_t sentinel) const {
        for (uint32_t offset = 0; offset < length; ++offset) {
            const std::size_t index =
                static_cast<std::size_t>((begin + offset) & (data.size() - 1));
            if (data[index] != sentinel) {
                return false;
            }
        }
        return true;
    }
};

void writeBurstAfterAllow(SbaTarget& target, const CfgPg& groups,
                          const Transaction& transaction,
                          MemoryImage& memory, uint8_t pattern) {
    const Verdict verdict = target.check(groups, transaction);
    if (verdict.allowed) {
        for (uint32_t offset = 0; offset < transaction.length; ++offset) {
            memory.at(static_cast<uint64_t>(transaction.address) + offset) =
                pattern;
        }
    }
}

void testLittleEndianRegisterModel() {
    std::uint8_t bytes[4] = {};
    storeLittleEndian32(bytes, 0x12345678u);
    CHECK_EQ(bytes[0], static_cast<uint8_t>(0x78));
    CHECK_EQ(bytes[1], static_cast<uint8_t>(0x56));
    CHECK_EQ(bytes[2], static_cast<uint8_t>(0x34));
    CHECK_EQ(bytes[3], static_cast<uint8_t>(0x12));
    CHECK_EQ(loadLittleEndian32(bytes), 0x12345678u);

    CHECK_EQ(decodeSizeCode(0), 0u);
    CHECK_EQ(sizeFormulaForCode(0), 512u);
    CHECK_EQ(decodeSizeCode(1), 1024u);
    CHECK_EQ(decodeSizeCode(3), 4096u);
    CHECK_EQ(decodeSizeCode(15), 1u << 24);

    RegionConfig region = makeRegion(0x20000000u, 1, 0x05, 0x0A);
    CHECK_EQ(encodeRegionRegister(region), 0x20000001u);
    RegionRegisterFields fields = decodeRegionRegister(encodeRegionRegister(region));
    CHECK_EQ(fields.base, 0x20000000u);
    CHECK_EQ(fields.size_code, 1u);
    CHECK(!fields.locked);

    region.locked = true;
    CHECK_EQ(encodeRegionRegister(region), 0x20000011u);
    fields = decodeRegionRegister(encodeRegionRegister(region));
    CHECK(fields.locked);
    CHECK_EQ(encodePermissionRegister(0x0Fu), 0x0Fu);

    SbaTarget target(3);
    RegionSet regions{};
    regions[1] = region;
    CHECK_EQ(target.loadRegions(regions), Status::Ok);

    CHECK_EQ(target.readRegister32(RegisterId::Region1), 0x20000011u);
    CHECK_EQ(target.readRegister32(RegisterId::Read1), 0x05u);
    CHECK_EQ(target.readRegister32(RegisterId::Write1), 0x0Au);

    const auto& image = target.registerImage();
    const std::size_t reg1_offset =
        static_cast<std::size_t>(RegisterId::Region1) * 4u;
    CHECK_EQ(image[reg1_offset + 0], static_cast<uint8_t>(0x11));
    CHECK_EQ(image[reg1_offset + 1], static_cast<uint8_t>(0x00));
    CHECK_EQ(image[reg1_offset + 2], static_cast<uint8_t>(0x00));
    CHECK_EQ(image[reg1_offset + 3], static_cast<uint8_t>(0x20));
}

void testRealGroupMappingIgnoresSelfReport() {
    CfgPg groups;
    CHECK_EQ(groups.mapInitiator(kCpuId, Group::Group0), Status::Ok);
    CHECK_EQ(groups.mapInitiator(kDmaId, Group::Group2), Status::Ok);
    CHECK_EQ(groups.mapInitiator(kCryptoId, Group::Group3), Status::Ok);
    CHECK_EQ(groups.cfgconWord(), 0u);

    SbaTarget target;
    RegionSet regions{};
    regions[0].read_groups = 0x01u;
    regions[0].write_groups = 0x01u;
    regions[1] = makeRegion(0x10000000u, 3, 0x0Cu, 0x04u);
    CHECK_EQ(target.loadRegions(regions), Status::Ok);

    const Transaction dma_read =
        makeTransaction(kDmaId, 0x10000010u, 16, AccessKind::Read, 0);
    Verdict verdict = target.evaluate(groups, dma_read);
    CHECK(verdict.allowed);
    CHECK_EQ(verdict.resolved_group, 2u);
    CHECK_EQ(verdict.region_index, 1u);

    const Transaction dma_write =
        makeTransaction(kDmaId, 0x10000020u, 16, AccessKind::Write, 0);
    verdict = target.evaluate(groups, dma_write);
    CHECK(verdict.allowed);
    CHECK_EQ(verdict.resolved_group, 2u);

    const Transaction crypto_read =
        makeTransaction(kCryptoId, 0x10000030u, 16, AccessKind::Read);
    verdict = target.evaluate(groups, crypto_read);
    CHECK(verdict.allowed);
    CHECK_EQ(verdict.resolved_group, 3u);

    const Transaction crypto_write =
        makeTransaction(kCryptoId, 0x10000040u, 16, AccessKind::Write);
    verdict = target.evaluate(groups, crypto_write);
    CHECK(!verdict.allowed);
    CHECK_EQ(verdict.status, Status::Denied);
    CHECK_EQ(verdict.resolved_group, 3u);

    const Transaction cpu_foreground =
        makeTransaction(kCpuId, 0x10000050u, 4, AccessKind::Read);
    verdict = target.evaluate(groups, cpu_foreground);
    CHECK(!verdict.allowed);
    CHECK_EQ(verdict.region_index, 1u);

    const Transaction cpu_background =
        makeTransaction(kCpuId, 0x00001000u, 4, AccessKind::Read);
    verdict = target.evaluate(groups, cpu_background);
    CHECK(verdict.allowed);
    CHECK_EQ(verdict.region_index, 0u);

    const Transaction unmapped_master =
        makeTransaction(0x7F, 0x00002000u, 4, AccessKind::Read);
    verdict = target.evaluate(groups, unmapped_master);
    CHECK(verdict.allowed);
    CHECK_EQ(verdict.resolved_group, 0u);
    CHECK(!target.faultLatched());
}

void testForegroundValidationAndZeroOverlap() {
    SbaTarget target;
    RegionSet overlapping{};
    overlapping[1] = makeRegion(0x10000000u, 3, 0x0Fu, 0x0Fu);
    overlapping[2] = makeRegion(0x10000400u, 1, 0x0Fu, 0x0Fu);
    CHECK_EQ(target.loadRegions(overlapping), Status::RegionOverlap);
    CHECK_EQ(target.region(1).size_code, 0u);
    CHECK_EQ(target.region(2).size_code, 0u);

    RegionSet misaligned{};
    misaligned[1] = makeRegion(0x10000004u, 1, 0x0Fu, 0x0Fu);
    CHECK_EQ(target.loadRegions(misaligned), Status::RegionAlignment);
    CHECK_EQ(target.region(1).size_code, 0u);

    RegionSet wrapped{};
    wrapped[1] = makeRegion(0xFFFFFC00u, 1, 0x0Fu, 0x0Fu);
    CHECK_EQ(target.loadRegions(wrapped), Status::AddressWrap);

    RegionSet adjacent{};
    adjacent[1] = makeRegion(0x10000000u, 1, 0x0Fu, 0x0Fu);
    adjacent[2] = makeRegion(0x10000400u, 1, 0x0Fu, 0x0Fu);
    CHECK_EQ(target.loadRegions(adjacent), Status::Ok);
    CHECK_EQ(target.region(1).size_code, 1u);
    CHECK_EQ(target.region(2).size_code, 1u);

    RegionSet masked_region{};
    masked_region[1] = makeRegion(0x10000800u, 1, 0x10u, 0x00u);
    CHECK_EQ(target.loadRegions(masked_region), Status::InvalidMask);
}

void testCrossRegionBurstIsAtomic() {
    CfgPg groups;
    SbaTarget target;
    RegionSet regions{};
    regions[1] = makeRegion(0x20000000u, 3, 0x0Fu, 0x0Fu);
    CHECK_EQ(target.loadRegions(regions), Status::Ok);

    MemoryImage memory(0x2000, 0xA5);
    const Transaction crosses_forward =
        makeTransaction(kDmaId, 0x20000F00u, 0x0200u, AccessKind::Write);
    writeBurstAfterAllow(target, groups, crosses_forward, memory, 0x5A);

    CHECK(target.faultLatched());
    CHECK_EQ(target.firstFault().code,
             static_cast<uint8_t>(FaultCode::CrossRegionBoundary));
    CHECK(memory.allSentinel(0x20000F00u, 0x0200u, 0xA5));

    SbaTarget entry_target;
    RegionSet entry_regions{};
    entry_regions[1] = makeRegion(0x20000000u, 3, 0x0Fu, 0x0Fu);
    CHECK_EQ(entry_target.loadRegions(entry_regions), Status::Ok);
    const Transaction enters_foreground =
        makeTransaction(kDmaId, 0x1FFFFF80u, 0x0100u, AccessKind::Write);
    Verdict entry_verdict = entry_target.check(groups, enters_foreground);
    CHECK(!entry_verdict.allowed);
    CHECK_EQ(entry_verdict.status, Status::CrossRegionBoundary);

    SbaTarget two_foregrounds;
    RegionSet two_regions{};
    two_regions[1] = makeRegion(0x30000000u, 1, 0x0Fu, 0x0Fu);
    two_regions[2] = makeRegion(0x30000400u, 1, 0x0Fu, 0x0Fu);
    CHECK_EQ(two_foregrounds.loadRegions(two_regions), Status::Ok);
    const Transaction between_foregrounds =
        makeTransaction(kDmaId, 0x30000300u, 0x0200u, AccessKind::Write);
    Verdict boundary_verdict =
        two_foregrounds.check(groups, between_foregrounds);
    CHECK(!boundary_verdict.allowed);
    CHECK_EQ(boundary_verdict.status, Status::CrossRegionBoundary);

    const Transaction contained =
        makeTransaction(kDmaId, 0x20000010u, 0x0010u, AccessKind::Read);
    CHECK(target.evaluate(groups, contained).allowed);
}

void testPermissionDecisionAndNoPartialWrite() {
    CfgPg groups;
    CHECK_EQ(groups.mapInitiator(kDmaId, Group::Group1), Status::Ok);
    CHECK_EQ(groups.mapInitiator(kCryptoId, Group::Group2), Status::Ok);

    SbaTarget target;
    RegionSet regions{};
    regions[0].read_groups = 0x00u;
    regions[0].write_groups = 0x00u;
    regions[1] = makeRegion(0x40000000u, 3, 0x02u, 0x04u);
    CHECK_EQ(target.loadRegions(regions), Status::Ok);

    MemoryImage memory(0x1000, 0xCC);
    const Transaction denied_write =
        makeTransaction(kDmaId, 0x40000020u, 0x0040u, AccessKind::Write);
    writeBurstAfterAllow(target, groups, denied_write, memory, 0x7E);
    CHECK(target.faultLatched());
    CHECK(memory.allSentinel(0x40000020u, 0x0040u, 0xCC));

    const Transaction allowed_read =
        makeTransaction(kDmaId, 0x40000030u, 0x0020u, AccessKind::Read);
    CHECK(target.check(groups, allowed_read).allowed);

    const Transaction crypto_read =
        makeTransaction(kCryptoId, 0x40000040u, 0x0020u, AccessKind::Read);
    CHECK(!target.check(groups, crypto_read).allowed);

    const Transaction allowed_write =
        makeTransaction(kCryptoId, 0x40000050u, 0x0040u, AccessKind::Write);
    writeBurstAfterAllow(target, groups, allowed_write, memory, 0x7E);
    CHECK(!memory.allSentinel(0x40000050u, 0x0040u, 0xCC));
    for (uint32_t offset = 0; offset < 0x0040u; ++offset) {
        CHECK_EQ(memory.at(uint64_t{0x40000050u} + offset),
                 static_cast<uint8_t>(0x7E));
    }

    const Transaction background_write =
        makeTransaction(kDmaId, 0x50000000u, 0x0010u, AccessKind::Write);
    Verdict background_verdict = target.check(groups, background_write);
    CHECK(!background_verdict.allowed);
    CHECK_EQ(background_verdict.region_index, 0u);
}

void testPgLockAndRegionLockAreIrreversibleUntilReset() {
    CfgPg groups;
    CHECK_EQ(groups.mapInitiator(kCpuId, Group::Group0), Status::Ok);
    CHECK_EQ(groups.mapInitiator(kCpuId, Group::Group1), Status::Ok);
    CHECK_EQ(groups.lockPg(), Status::Ok);
    CHECK(groups.pgLocked());
    CHECK_EQ(groups.cfgconWord(), kCfgConPgLockBit);
    CHECK_EQ(groups.mapInitiator(kCpuId, Group::Group3), Status::Locked);
    CHECK_EQ(groups.groupValueFor(kCpuId), 1u);
    CHECK_EQ(groups.writeCfgpgWord(0xFFFFFFFFu), Status::Locked);
    CHECK_EQ(groups.writeCfgconWord(0u), Status::Locked);
    CHECK(groups.pgLocked());

    groups.reset();
    CHECK(!groups.pgLocked());
    CHECK_EQ(groups.groupValueFor(kCpuId), 0u);
    CHECK_EQ(groups.mapInitiator(kCpuId, Group::Group2), Status::Ok);

    SbaArbiter arbiter(1);
    CHECK_EQ(arbiter.cfgpg().mapInitiator(kDmaId, Group::Group2), Status::Ok);
    arbiter.cfgpg().lockPg();
    CHECK_EQ(arbiter.cfgpg().mapInitiator(kDmaId, Group::Group3),
             Status::Locked);
    arbiter.reset();
    CHECK(!arbiter.cfgpg().pgLocked());
    CHECK_EQ(arbiter.cfgpg().groupValueFor(kDmaId), 0u);

    SbaTarget target;
    RegionSet regions{};
    regions[1] = makeRegion(0x60000000u, 3, 0x0Fu, 0x0Fu);
    CHECK_EQ(target.loadRegions(regions), Status::Ok);
    CHECK_EQ(target.lockRegion(1), Status::Ok);
    CHECK(target.region(1).locked);
    CHECK_EQ(target.setPermissionMasks(1, 0x00u, 0x00u), Status::Locked);
    CHECK_EQ(target.writeRegister32(RegisterId::Read1, 0x00u),
             Status::Locked);

    const RegionConfig same_locked =
        makeRegion(0x60000000u, 3, 0x0Fu, 0x0Fu, true);
    CHECK_EQ(target.configureRegion(1, same_locked), Status::Ok);

    const RegionConfig changed_locked =
        makeRegion(0x60001000u, 3, 0x0Fu, 0x0Fu, true);
    CHECK_EQ(target.configureRegion(1, changed_locked), Status::Locked);

    const uint32_t changed_register =
        encodeRegionRegister(makeRegion(0x60000000u, 2, 0x0Fu, 0x0Fu, true));
    CHECK_EQ(target.writeRegister32(RegisterId::Region1, changed_register),
             Status::Locked);

    CfgPg default_groups;
    const Transaction locked_region_write =
        makeTransaction(kCpuId, 0x60000010u, 4, AccessKind::Write);
    CHECK(target.check(default_groups, locked_region_write).allowed);

    target.reset();
    CHECK(!target.region(1).locked);
    CHECK_EQ(target.setPermissionMasks(1, 0x00u, 0x00u), Status::Ok);
}

void testFirstErrorLatchesAndMulti() {
    CfgPg groups;
    SbaTarget target;

    const Transaction first =
        makeTransaction(kDmaId, 0x12345678u, 4, AccessKind::Write);
    Verdict first_verdict = target.check(groups, first);
    CHECK(!first_verdict.allowed);
    CHECK_EQ(first_verdict.status, Status::Denied);

    const FaultRecord& first_fault = target.firstFault();
    CHECK(first_fault.latched);
    CHECK(!first_fault.multiple);
    CHECK_EQ(first_fault.initiator_id, kDmaId);
    CHECK_EQ(first_fault.address, 0x12345678u);
    CHECK_EQ(first_fault.code,
             static_cast<uint8_t>(FaultCode::PermissionDenied));
    CHECK_EQ(first_fault.occurrence_count, 1u);
    CHECK_EQ(target.elog1(), 0x00000501u);
    CHECK_EQ(target.elog2(), 0x12345678u);

    const auto& image = target.registerImage();
    const std::size_t elog1_offset =
        static_cast<std::size_t>(RegisterId::ErrorLog1) * 4u;
    const std::size_t elog2_offset =
        static_cast<std::size_t>(RegisterId::ErrorLog2) * 4u;
    CHECK_EQ(image[elog1_offset + 0], static_cast<uint8_t>(0x01));
    CHECK_EQ(image[elog1_offset + 1], static_cast<uint8_t>(0x05));
    CHECK_EQ(image[elog1_offset + 2], static_cast<uint8_t>(0x00));
    CHECK_EQ(image[elog1_offset + 3], static_cast<uint8_t>(0x00));
    CHECK_EQ(image[elog2_offset + 0], static_cast<uint8_t>(0x78));
    CHECK_EQ(image[elog2_offset + 1], static_cast<uint8_t>(0x56));
    CHECK_EQ(image[elog2_offset + 2], static_cast<uint8_t>(0x34));
    CHECK_EQ(image[elog2_offset + 3], static_cast<uint8_t>(0x12));

    const Transaction second =
        makeTransaction(kCryptoId, 0xAAAAAAAAu, 8, AccessKind::Read);
    CHECK(!target.check(groups, second).allowed);

    const Transaction third =
        makeTransaction(kCpuId, 0xBBBBBBBBu, 16, AccessKind::Write);
    CHECK(!target.check(groups, third).allowed);

    const FaultRecord& latched = target.firstFault();
    CHECK(latched.multiple);
    CHECK_EQ(latched.initiator_id, kDmaId);
    CHECK_EQ(latched.address, 0x12345678u);
    CHECK_EQ(latched.code,
             static_cast<uint8_t>(FaultCode::PermissionDenied));
    CHECK_EQ(latched.occurrence_count, 3u);
    CHECK(target.multipleErrors());
    CHECK_EQ(target.elog1() & kElogMultiBit, kElogMultiBit);
    CHECK_EQ(target.elog1() & kElogInitiatorMask, 0x00000500u);
    CHECK_EQ(target.elog2(), 0x12345678u);

    CHECK_EQ(target.writeRegister32(RegisterId::MultipleErrorClear, 1u),
             Status::Ok);
    CHECK(!target.faultLatched());
    CHECK(!target.multipleErrors());
    CHECK_EQ(target.elog1(), 0u);
    CHECK_EQ(target.elog2(), 0u);
    CHECK_EQ(target.readRegister32(RegisterId::ErrorLog1), 0u);

    const Transaction after_clear =
        makeTransaction(0x07, 0x00001000u, 4, AccessKind::Read);
    CHECK(!target.check(groups, after_clear).allowed);
    CHECK(target.faultLatched());
    CHECK(!target.firstFault().multiple);
    CHECK_EQ(target.firstFault().initiator_id, 0x07u);
    CHECK_EQ(target.firstFault().address, 0x00001000u);

    SbaTarget single_clear_target;
    CHECK(!single_clear_target.check(groups, first).allowed);
    CHECK_EQ(single_clear_target.clearSingleError(), Status::Ok);
    CHECK(!single_clear_target.faultLatched());
}

void testArbiterRoutingAndTargetFaultIsolation() {
    SbaArbiter arbiter(2);

    RegionSet target_zero{};
    target_zero[0].read_groups = 0x01u;
    target_zero[0].write_groups = 0x01u;
    CHECK_EQ(arbiter.loadRegions(0, target_zero), Status::Ok);

    RegionSet target_one{};
    target_one[1] = makeRegion(0x70000000u, 3, 0x0Fu, 0x0Fu);
    CHECK_EQ(arbiter.loadRegions(1, target_one), Status::Ok);

    const Transaction background_cpu =
        makeTransaction(kCpuId, 0x00001000u, 4, AccessKind::Read);
    CHECK(arbiter.check(0, background_cpu).allowed);
    CHECK(arbiter.admit(0, background_cpu).allowed);

    const Transaction protected_dma =
        makeTransaction(kDmaId, 0x70000010u, 16, AccessKind::Write);
    CHECK(arbiter.check(1, protected_dma).allowed);

    const Transaction denied_target_one =
        makeTransaction(kDmaId, 0x00002000u, 4, AccessKind::Read);
    Verdict denied = arbiter.check(1, denied_target_one);
    CHECK(!denied.allowed);
    CHECK_EQ(denied.status, Status::Denied);

    CHECK_EQ(arbiter.check(9, background_cpu).status,
             Status::InvalidTarget);
    CHECK(!arbiter.hasTarget(2));
    CHECK_EQ(arbiter.targetCount(), 2u);
    CHECK(!arbiter.target(0).faultLatched());
    CHECK(arbiter.target(1).faultLatched());
    CHECK_EQ(arbiter.target(1).firstFault().address, 0x00002000u);
}

}  // namespace

int main() {
    testLittleEndianRegisterModel();
    testRealGroupMappingIgnoresSelfReport();
    testForegroundValidationAndZeroOverlap();
    testCrossRegionBurstIsAtomic();
    testPermissionDecisionAndNoPartialWrite();
    testPgLockAndRegionLockAreIrreversibleUntilReset();
    testFirstErrorLatchesAndMulti();
    testArbiterRoutingAndTargetFaultIsolation();

    if (g_check_failures == 0) {
        std::printf("PASS: PIC32MZ SBA unit tests\n");
        return 0;
    }
    std::printf("FAIL: %d check(s) failed\n", g_check_failures);
    return 1;
}

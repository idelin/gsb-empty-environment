#include "esp_security/esp_security.hpp"

#include <iostream>

namespace {

using namespace esp_security;

int failures = 0;

void reportFailure(bool condition, const char *expression, const char *file,
                   int line) {
    if (condition) {
        return;
    }
    std::cerr << file << ':' << line << ": check failed: " << expression
              << '\n';
    ++failures;
}

#define CHECK(expression)                                                      \
    reportFailure(static_cast<bool>(expression), #expression, __FILE__,        \
                  __LINE__)

void testWclEntryAndTrigger() {
    WorldController wcl(World::World1);
    CHECK(wcl.configureEntry(1, 0x40001000U, true).accepted);
    CHECK(wcl.configureEntry(2, 0x40002000U, true).accepted);
    CHECK(wcl.setTriggerAddress(0x42000000U).accepted);

    CHECK(wcl.fetch(0x40001000U, World::World0).accepted);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 1);
    CHECK(wcl.activeEntry() == 1);
    CHECK(wcl.statusRecord(1).has_value());
    CHECK(wcl.statusRecord(1)->from_world == World::World1);
    CHECK(wcl.statusRecord(1)->from_entry == 0);

    CHECK(!wcl.fetch(0x40002800U, World::World1).accepted);
    CHECK(wcl.lastFault() == WclFault::UnpreparedWorldSwitch);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 1);

    CHECK(wcl.prepare(World::World1).accepted);
    CHECK(!wcl.trigger(0x42000004U).accepted);
    CHECK(wcl.lastFault() == WclFault::TriggerAddressMismatch);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 1);

    CHECK(wcl.fetch(0x42000000U, World::World1).accepted);
    CHECK(wcl.currentWorld() == World::World1);
    CHECK(wcl.statusDepth() == 0);
    CHECK(wcl.activeEntry() == 0);

    WorldController unstacked(World::World0);
    CHECK(!unstacked.prepare(World::World1).accepted);
    CHECK(unstacked.lastFault() == WclFault::StatusStackUnderflow);
}

void testWclIllegalEntry() {
    WorldController wcl(World::World1);
    CHECK(wcl.configureEntry(1, 0x40001000U, true).accepted);
    CHECK(wcl.configureEntry(3, 0x40003000U, false).accepted);

    CHECK(!wcl.fetch(0x40001080U, World::World0).accepted);
    CHECK(wcl.lastFault() == WclFault::EntryCheckRejected);
    CHECK(wcl.currentWorld() == World::World1);
    CHECK(wcl.statusDepth() == 0);

    CHECK(!wcl.fetch(0x40003000U, World::World0).accepted);
    CHECK(wcl.lastFault() == WclFault::EntryCheckRejected);

    CHECK(wcl.setEntryCheckMask(0).accepted);
    CHECK(!wcl.fetch(0x40001000U, World::World0).accepted);
    CHECK(wcl.lastFault() == WclFault::EntryCheckRejected);
    CHECK(wcl.currentWorld() == World::World1);
}

void testWclConfigurationLock() {
    WorldController wcl(World::World1);
    CHECK(wcl.configureEntry(1, 0x40001000U, true).accepted);
    CHECK(wcl.setTriggerAddress(0x42000000U).accepted);
    CHECK(wcl.lockWorldUpdate().accepted);
    CHECK(wcl.worldUpdateLocked());

    CHECK(!wcl.configureEntry(2, 0x40002000U, true).accepted);
    CHECK(wcl.lastFault() == WclFault::ConfigurationLocked);
    CHECK(!wcl.setEntryCheckMask(0x0003U).accepted);
    CHECK(wcl.lastFault() == WclFault::ConfigurationLocked);
    CHECK(!wcl.setTriggerAddress(0x42000004U).accepted);
    CHECK(wcl.lastFault() == WclFault::ConfigurationLocked);
    CHECK(wcl.entry(1).address == 0x40001000U);
    CHECK(wcl.triggerAddress() == 0x42000000U);

    CHECK(wcl.enterWorld0(0x40001000U).accepted);
    CHECK(wcl.prepare(World::World1).accepted);
    CHECK(wcl.trigger(0x42000000U).accepted);
    CHECK(wcl.currentWorld() == World::World1);

    wcl.coldReset(World::World1);
    CHECK(!wcl.worldUpdateLocked());
    CHECK(wcl.currentWorld() == World::World1);
    CHECK(!wcl.entry(1).configured);
    CHECK(wcl.configureEntry(1, 0x40001000U, true).accepted);
}

void testNestedInterruptStatusTable() {
    WorldController wcl(World::World1);
    CHECK(wcl.configureEntry(1, 0x40001000U, true).accepted);
    CHECK(wcl.configureEntry(2, 0x40002000U, true).accepted);
    CHECK(wcl.setTriggerAddress(0x42000000U).accepted);

    CHECK(wcl.fetch(0x40001000U, World::World0).accepted);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 1);
    CHECK(wcl.statusRecord(1)->from_world == World::World1);

    CHECK(wcl.enterWorld0(0x40002000U).accepted);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 2);
    CHECK(wcl.activeEntry() == 2);
    CHECK(wcl.statusRecord(2).has_value());
    CHECK(wcl.statusRecord(2)->from_world == World::World0);
    CHECK(wcl.statusRecord(2)->from_entry == 1);

    CHECK(!wcl.fetch(0x42000000U, World::World1).accepted);
    CHECK(wcl.lastFault() == WclFault::UnpreparedWorldSwitch);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 2);

    CHECK(!wcl.prepare(World::World1).accepted);
    CHECK(wcl.lastFault() == WclFault::ReverseOrderViolation);
    CHECK(wcl.statusDepth() == 2);

    CHECK(wcl.prepare(World::World0).accepted);
    CHECK(!wcl.trigger(0x42000004U).accepted);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 2);

    CHECK(wcl.trigger(0x42000000U).accepted);
    CHECK(wcl.currentWorld() == World::World0);
    CHECK(wcl.statusDepth() == 1);
    CHECK(wcl.activeEntry() == 1);

    CHECK(wcl.prepare(World::World1).accepted);
    CHECK(wcl.trigger(0x42000000U).accepted);
    CHECK(wcl.currentWorld() == World::World1);
    CHECK(wcl.statusDepth() == 0);
    CHECK(!wcl.statusRecord(1).has_value());

    CHECK(wcl.fetch(0x40002000U, World::World1).accepted);
}

void testWclStatusStackOverflow() {
    WorldController wcl(World::World1);
    for (std::size_t entry = 1; entry <= kWorldEntryCount; ++entry) {
        const Address address =
            static_cast<Address>(0x40001000U + (entry - 1U) * 0x1000U);
        CHECK(wcl.configureEntry(entry, address, true).accepted);
    }

    CHECK(wcl.enterWorld0(0x40001000U).accepted);
    for (std::size_t entry = 2; entry <= kWorldEntryCount; ++entry) {
        const Address address =
            static_cast<Address>(0x40001000U + (entry - 1U) * 0x1000U);
        CHECK(wcl.enterWorld0(address).accepted);
    }
    CHECK(wcl.statusDepth() == kWorldEntryCount);

    CHECK(!wcl.enterWorld0(0x40001000U).accepted);
    CHECK(wcl.lastFault() == WclFault::StatusStackOverflow);
    CHECK(wcl.statusDepth() == kWorldEntryCount);
    CHECK(wcl.currentWorld() == World::World0);
}

void installSegmentedMap(PermissionManager &pms) {
    const Address iram_base = 0x40000000U;
    const Address iram_split0 = 0x40001000U;
    const Address iram_split1 = 0x40002000U;
    const Address dram_base = 0x3FC80000U;
    const Address dram_split = 0x3FC81000U;

    CHECK(pms.configureIram0(iram_base, 0x3000U, iram_split0, iram_split1)
              .accepted);
    CHECK(pms.configureDram0(dram_base, 0x2000U, dram_split).accepted);
}

void testPmsCrossBoundary() {
    PermissionManager pms;
    installSegmentedMap(pms);

    CHECK(pms.setPermissions(RegionId::Iram0Segment0, World::World1,
                             kPermReadWrite)
              .accepted);
    CHECK(pms.setPermissions(RegionId::Iram0Segment1, World::World1,
                             kPermNone)
              .accepted);

    PmsResult result = pms.checkAccess(World::World1, 0x40000FFEU, 4U,
                                       AccessType::Read);
    CHECK(!result.accepted);
    CHECK(result.fault == PmsFault::PermissionDenied);
    CHECK(result.fault_address == 0x40001000U);
    CHECK(result.fault_region == RegionId::Iram0Segment1);
    CHECK(result.crossed_boundary);
    CHECK((result.touched_regions &
           (kIram0Segment0Mask | kIram0Segment1Mask)) ==
          (kIram0Segment0Mask | kIram0Segment1Mask));

    CHECK(pms.checkAccess(World::World1, 0x40000002U, 4U, AccessType::Read)
              .accepted);

    CHECK(pms.setPermissions(RegionId::Iram0Segment1, World::World1,
                             kPermReadWrite)
              .accepted);
    result = pms.checkAccess(World::World1, 0x40000FFEU, 4U, AccessType::Read);
    CHECK(result.accepted);
    CHECK(result.crossed_boundary);
    CHECK((result.touched_regions &
           (kIram0Segment0Mask | kIram0Segment1Mask)) ==
          (kIram0Segment0Mask | kIram0Segment1Mask));
}

void testPmsLockAndInvalidSplit() {
    PermissionManager pms;
    installSegmentedMap(pms);

    PmsResult inverted = pms.configureIram0(0x40000000U, 0x3000U, 0x40002000U,
                                            0x40001000U);
    CHECK(!inverted.accepted);
    CHECK(inverted.fault == PmsFault::SplitOrderViolation);
    CHECK(pms.iram0Split0() == 0x40001000U);
    CHECK(pms.iram0Split1() == 0x40002000U);

    CHECK(pms.setPermissions(RegionId::Dram0Segment1, World::World1,
                             kPermExecute)
              .accepted);
    CHECK(pms.lockPms().accepted);
    CHECK(pms.locked());

    CHECK(!pms.setPermissions(RegionId::Dram0Segment1, World::World1, kPermAll)
               .accepted);
    CHECK(pms.lastFault() == PmsFault::Locked);
    CHECK(!pms.setPermissions(RegionId::Dram0Segment1, World::World0, kPermNone)
               .accepted);
    CHECK(pms.lastFault() == PmsFault::Locked);
    CHECK(pms.permissions(RegionId::Dram0Segment1, World::World1) ==
          kPermExecute);
    CHECK(!pms.configureIram0(0x40000000U, 0x3000U, 0x40000800U,
                              0x40001800U)
               .accepted);
    CHECK(pms.lastFault() == PmsFault::Locked);
    CHECK(!pms.configureDram0(0x3FC80000U, 0x2000U, 0x3FC81000U).accepted);
    CHECK(pms.lastFault() == PmsFault::Locked);

    pms.coldReset();
    CHECK(!pms.locked());
    CHECK(pms.permissions(RegionId::Dram0Segment1, World::World0) == kPermAll);
    CHECK(pms.permissions(RegionId::Dram0Segment1, World::World1) == kPermNone);
}

void testPmsRegionMaskAndUnmapped() {
    PermissionManager pms;
    installSegmentedMap(pms);
    CHECK(pms.setPermissions(RegionId::Dram0Segment1, World::World1, kPermRead)
              .accepted);

    CHECK(pms.checkAccess(World::World1, 0x3FC81800U, 4U, AccessType::Read,
                          kDram0Segment1Mask)
              .accepted);
    PmsResult result = pms.checkAccess(World::World1, 0x3FC81800U, 4U,
                                       AccessType::Read, kDram0Segment0Mask);
    CHECK(!result.accepted);
    CHECK(result.fault == PmsFault::RegionMaskDenied);
    CHECK(result.fault_region == RegionId::Dram0Segment1);

    result = pms.checkAccess(World::World1, 0x3FC81800U, 4U, AccessType::Write);
    CHECK(!result.accepted);
    CHECK(result.fault == PmsFault::PermissionDenied);

    result = pms.checkAccess(World::World1, 0x50000000U, 4U, AccessType::Read);
    CHECK(!result.accepted);
    CHECK(result.fault == PmsFault::Unmapped);
    CHECK(result.fault_address == 0x50000000U);

    result = pms.checkAccess(World::World0, 0xFFFFFFFFU, 2U, AccessType::Read);
    CHECK(!result.accepted);
    CHECK(result.fault == PmsFault::AddressOverflow);
}

void testGdmaIsolation() {
    PermissionManager pms;
    installSegmentedMap(pms);
    CHECK(pms.setPermissions(RegionId::Dram0Segment0, World::World1, kPermNone)
              .accepted);
    CHECK(pms.setPermissions(RegionId::Dram0Segment1, World::World1,
                             kPermReadWrite)
              .accepted);
    CHECK(pms.setPermissions(RegionId::Peripheral, World::World1,
                             kPermReadWrite)
              .accepted);

    GdmaController gdma(pms);
    CHECK(gdma.configureChannel(0, World::World1, kDram0Segment1Mask).accepted);
    CHECK(!gdma.configureChannel(1, World::World1,
                                 static_cast<RegionMask>(0x80U))
               .accepted);
    CHECK(gdma.lastResult().fault == GdmaFault::InvalidConfiguration);
    CHECK(gdma.configureChannel(1, World::World1, kDram0Segment1Mask, false)
              .accepted);

    GdmaTransfer transfer{};
    transfer.descriptor = 0x3FC81800U;
    transfer.descriptor_bytes = 0x20U;
    transfer.source = 0x3FC81800U;
    transfer.destination = 0x3FC81820U;
    transfer.length = 0x20U;

    CHECK(gdma.transfer(0, transfer).accepted);
    CHECK(gdma.completedTransfers() == 1);

    GdmaTransfer denied_destination = transfer;
    denied_destination.destination = 0x3FC80800U;
    GdmaResult result = gdma.transfer(0, denied_destination);
    CHECK(!result.accepted);
    CHECK(result.aborted);
    CHECK(result.fault == GdmaFault::BusFault);
    CHECK(result.stage == GdmaStage::Destination);
    CHECK(gdma.completedTransfers() == 1);

    GdmaTransfer denied_descriptor = transfer;
    denied_descriptor.descriptor = 0x3FC80800U;
    result = gdma.transfer(0, denied_descriptor);
    CHECK(!result.accepted);
    CHECK(result.stage == GdmaStage::Descriptor);
    CHECK(gdma.completedTransfers() == 1);

    GdmaTransfer crossed_source = transfer;
    crossed_source.source = 0x3FC80FFEU;
    crossed_source.length = 4U;
    result = gdma.transfer(0, crossed_source);
    CHECK(!result.accepted);
    CHECK(result.stage == GdmaStage::Source);
    CHECK(result.aborted);
    CHECK(gdma.completedTransfers() == 1);

    CHECK(pms.setPermissions(RegionId::Dram0Segment0, World::World1,
                             kPermReadWrite)
              .accepted);
    GdmaTransfer mask_denied = transfer;
    mask_denied.source = 0x3FC81800U;
    mask_denied.destination = 0x3FC80820U;
    result = gdma.transfer(0, mask_denied);
    CHECK(!result.accepted);
    CHECK(result.stage == GdmaStage::Destination);
    CHECK(result.pms_fault == PmsFault::RegionMaskDenied);
    CHECK(gdma.completedTransfers() == 1);

    result = gdma.transfer(1, transfer);
    CHECK(!result.accepted);
    CHECK(result.fault == GdmaFault::ChannelDisabled);

    CHECK(!gdma.validateDescriptorChain(0, 0x3FC81800U, 0x10U, 0x200U)
               .accepted);
    CHECK(gdma.validateDescriptorChain(0, 0x3FC81800U, 0x10U, 2U).accepted);

    CHECK(gdma.bindPeripheral(0, World::World0, kDram0Segment1Mask).accepted);
    result = gdma.peripheralAccess(0, 0, 0x60000000U, 4U, AccessType::Read);
    CHECK(!result.accepted);
    CHECK(result.fault == GdmaFault::WorldMismatch);
    CHECK(result.stage == GdmaStage::Peripheral);

    CHECK(gdma.bindPeripheral(1, World::World1, kDram0Segment1Mask).accepted);
    CHECK(gdma.peripheralAccess(0, 1, 0x60000000U, 4U, AccessType::Read)
              .accepted);
}

void testPmsDefaults() {
    PermissionManager pms;
    CHECK(pms.geometry(RegionId::Iram0Segment0).configured);
    CHECK(pms.geometry(RegionId::Iram0Segment0).base == 0x40000000U);
    CHECK(pms.geometry(RegionId::Iram0Segment0).end == 0x40040000U);
    CHECK(pms.geometry(RegionId::Dram0Segment1).end == 0x3FCC0000U);
    CHECK(pms.geometry(RegionId::Flash).end == 0x43000000U);
    CHECK(pms.geometry(RegionId::Peripheral).end == 0x70000000U);
    CHECK(pms.permissions(RegionId::Iram0Segment0, World::World0) == kPermAll);
    CHECK(pms.permissions(RegionId::Iram0Segment0, World::World1) == kPermNone);
}

void testIntegratedFetchIsTransactional() {
    SecurityArbiter arbiter(World::World1);
    CHECK(arbiter.wcl().configureEntry(1, 0x40001000U, true).accepted);
    CHECK(arbiter.wcl().setTriggerAddress(0x42000000U).accepted);
    CHECK(arbiter.pms().setPermissions(RegionId::Iram0Segment0, World::World1,
                                       kPermAll)
              .accepted);

    SecurityFetchResult result =
        arbiter.fetch(0x40001800U, World::World0);
    CHECK(!result.accepted);
    CHECK(result.pms.accepted);
    CHECK(result.wcl.fault == WclFault::EntryCheckRejected);
    CHECK(arbiter.wcl().currentWorld() == World::World1);
    CHECK(arbiter.wcl().statusDepth() == 0);

    result = arbiter.fetch(0x40001000U, World::World0);
    CHECK(result.accepted);
    CHECK(arbiter.wcl().currentWorld() == World::World0);
    CHECK(arbiter.wcl().statusDepth() == 1);

    CHECK(arbiter.wcl().prepare(World::World1).accepted);
    CHECK(arbiter.pms().setPermissions(RegionId::Iram0Segment0, World::World0,
                                       kPermNone)
              .accepted);
    result = arbiter.fetch(0x40001000U, World::World0);
    CHECK(!result.accepted);
    CHECK(result.pms.fault == PmsFault::PermissionDenied);
    CHECK(arbiter.wcl().currentWorld() == World::World0);
    CHECK(arbiter.wcl().statusDepth() == 1);
}

} // namespace

int main() {
    testWclEntryAndTrigger();
    testWclIllegalEntry();
    testWclConfigurationLock();
    testNestedInterruptStatusTable();
    testWclStatusStackOverflow();
    testPmsCrossBoundary();
    testPmsLockAndInvalidSplit();
    testPmsRegionMaskAndUnmapped();
    testGdmaIsolation();
    testPmsDefaults();
    testIntegratedFetchIsTransactional();

    if (failures == 0) {
        std::cout << "all security arbitration tests passed\n";
        return 0;
    }
    std::cerr << failures << " security arbitration check(s) failed\n";
    return 1;
}

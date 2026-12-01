#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <vector>

#include "amdvi/amdvi.hpp"
#include "test_helpers.hpp"

using namespace amdvi;
using namespace amdvi_test;

namespace {

constexpr uint64_t kDeviceTablePa = 0x00010000ULL;
constexpr uint64_t kRootTablePa = 0x00100000ULL;
constexpr uint64_t kL2TablePa = 0x00200000ULL;
constexpr uint64_t kL1TablePa = 0x00300000ULL;
constexpr uint64_t kIrtPa = 0x00500000ULL;
constexpr uint64_t kOwnedLimit = 0x007FFFFFULL;
constexpr uint64_t kForeignPage = 0x01000000ULL;

PhysicalRange ownedRange() {
    return PhysicalRange{0, kOwnedLimit, true, true};
}

FlatMemoryImage imageWithDte(const DteBuilder& builder) {
    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, builder.bytes);
    return image;
}

DevicePolicy basePolicy() {
    DevicePolicy policy = makePolicy(1, {7});
    policy.ownedRanges = {ownedRange()};
    return policy;
}

DteBuilder validDte() {
    DteBuilder builder;
    builder.valid()
        .translation()
        .interruptValid()
        .mode(0)
        .domain(7)
        .intCtl(layout::dte::kIntCtlBasicIrte);
    return builder;
}

} // namespace

TEST_CASE(LegalMultiLevelLargePages) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);

    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(kL2TablePa, true, true, true, 2));

    std::vector<uint8_t> level2(4096, 0);
    putLe64(level2, 0, makePte(kL1TablePa, true, true, true, 1));
    putLe64(level2, 8, makePte(0x200000ULL, true, true, true, 0));

    std::vector<uint8_t> level1(4096, 0);
    putLe64(level1, 0, makePte(0x1000ULL, true, true, true, 0));
    putLe64(level1, 8, makePte(0x40000000ULL, true, true, true, 0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));
    image.addBlock(kL2TablePa, std::move(level2));
    image.addBlock(kL1TablePa, std::move(level1));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policy.ownedRanges = {ownedRange()};
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(device != nullptr);
    EXPECT_TRUE(hasCode(*device, ErrorCode::PteInvalidLargePage));

    bool has4k = false;
    bool has2m = false;
    for (const PhysicalRange& range : device->reachableRanges) {
        if (range.base == 0x1000ULL && range.limit == 0x1FFFULL) {
            has4k = true;
        }
        if (range.base == 0x200000ULL && range.limit == 0x3FFFFFULL) {
            has2m = true;
        }
    }
    EXPECT_TRUE(has4k);
    EXPECT_TRUE(has2m);
}

TEST_CASE(ArbitraryFirstOneLargePageEncoding) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);

    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(0x14000ULL, true, true, true, 0));
    putLe64(root, 8, makePte(0x40000ULL, true, true, true, 0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(report.ok());
    EXPECT_EQ(device->reachableRanges.size(), 2u);
    EXPECT_EQ(device->reachableRanges[0].base, 0x14000ULL);
    EXPECT_EQ(device->reachableRanges[0].limit, 0x17FFFULL);
    EXPECT_EQ(device->reachableRanges[1].base, 0x40000ULL);
    EXPECT_EQ(device->reachableRanges[1].limit, 0x7FFFFULL);
}

TEST_CASE(ReservedDteAndPteBits) {
    DteBuilder dte = validDte()
                         .mode(2)
                         .rootPointer(kRootTablePa)
                         .reservedDword0(5);

    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0,
            makePte(0x1000ULL, true, true, true, 0) |
                (uint64_t{1} << layout::pte::bitReserved0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::DteReservedBitSet));
    EXPECT_TRUE(hasCode(*device, ErrorCode::PteReservedBitSet));
}

TEST_CASE(DomainIdAliasAcrossTenants) {
    std::vector<uint8_t> table(32 * 2, 0);
    DteBuilder first = validDte().domain(7);
    DteBuilder second = validDte().domain(7);
    std::memcpy(table.data(), first.bytes.data(), first.bytes.size());
    std::memcpy(table.data() + 32, second.bytes.data(),
                second.bytes.size());

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, std::move(table));

    std::map<uint16_t, DevicePolicy> policies;
    policies[0] = makePolicy(1, {7});
    policies[1] = makePolicy(2, {7});

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 2});
    EXPECT_TRUE(hasCode(*findReport(report, 0),
                        ErrorCode::DteDomainAliasConflict));
    EXPECT_TRUE(hasCode(*findReport(report, 1),
                        ErrorCode::DteDomainAliasConflict));
}

TEST_CASE(LargePageCrossTenantOverflow) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);
    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(kForeignPage, true, true, true, 0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::DmaOwnerViolation));
    EXPECT_TRUE(device->reachableRanges.empty());
}

TEST_CASE(WriteProhibitedInterval) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);
    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(0x200000ULL, true, true, true, 0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policy.writeProhibitedRanges = {
        PhysicalRange{0x200000ULL, 0x200FFFULL, true, false}};
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::DmaWriteProhibited));
}

TEST_CASE(PageTableSelfLoop) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);
    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(kRootTablePa, true, true, true, 2));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::PteSelfLoop));
}

TEST_CASE(CrossLevelTableAlias) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);
    std::vector<uint8_t> root(4096, 0);
    std::vector<uint8_t> level2(4096, 0);
    putLe64(root, 0, makePte(kL2TablePa, true, true, true, 2));
    putLe64(level2, 0, makePte(kRootTablePa, true, true, true, 1));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));
    image.addBlock(kL2TablePa, std::move(level2));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::PteCrossLevelAlias));
}

TEST_CASE(RootPointerAlignmentAndRange) {
    DteBuilder misaligned =
        validDte().mode(2).rootPointer(kRootTablePa + 1ULL);
    FlatMemoryImage image = imageWithDte(misaligned);
    std::map<uint16_t, DevicePolicy> policies;
    policies[0] = basePolicy();
    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    EXPECT_TRUE(hasCode(*findReport(report, 0),
                        ErrorCode::DteRootNotAligned));

    Config config;
    config.maxPhyAddrBits = 24;
    DteBuilder overflow = validDte().mode(2).rootPointer(kForeignPage);
    FlatMemoryImage overflowImage = imageWithDte(overflow);
    VerificationReport overflowReport =
        Verifier(overflowImage, policies, config)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    EXPECT_TRUE(hasCode(*findReport(overflowReport, 0),
                        ErrorCode::DteRootOutOfRange));
}

TEST_CASE(IrteForgeryAndInjection) {
    DteBuilder dte = validDte()
                         .intCtl(layout::dte::kIntCtlBasicIrte)
                         .irtPointer(kIrtPa);

    std::vector<uint8_t> irt;
    auto append = [&irt](const std::vector<uint8_t>& entry) {
        irt.insert(irt.end(), entry.begin(), entry.end());
    };
    append(buildBasicIrte(42, 40));
    append(buildBasicIrte(7, 40));
    append(buildBasicIrte(42, 200));
    append(buildBasicIrte(42, 40, true));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kIrtPa, std::move(irt));

    std::map<uint16_t, DevicePolicy> policies;
    policies[0] = basePolicy();

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::IrteDestinationViolation));
    EXPECT_TRUE(hasCode(*device, ErrorCode::IrteVectorViolation));
    EXPECT_TRUE(hasCode(*device, ErrorCode::IrtePassThroughFlag));
}

TEST_CASE(InterruptPassthroughAndDisabledRemap) {
    DteBuilder passthrough =
        validDte()
            .intCtl(layout::dte::kIntCtlLegacyPassThrough);
    FlatMemoryImage passthroughImage = imageWithDte(passthrough);
    std::map<uint16_t, DevicePolicy> policies;
    policies[0] = basePolicy();
    VerificationReport passReport =
        Verifier(passthroughImage, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    EXPECT_TRUE(hasCode(*findReport(passReport, 0),
                        ErrorCode::DteInterruptPassthrough));

    DteBuilder noRemap;
    noRemap.valid().translation().domain(7).mode(0);
    FlatMemoryImage disabledImage = imageWithDte(noRemap);
    VerificationReport disabledReport =
        Verifier(disabledImage, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    EXPECT_TRUE(hasCode(*findReport(disabledReport, 0),
                        ErrorCode::DteInterruptRemapDisabled));
}

TEST_CASE(VapicSysMgtAndGuestOwnership) {
    DteBuilder dte = validDte()
                         .intCtl(layout::dte::kIntCtlVapicIrte)
                         .irtPointer(kIrtPa);
    std::vector<uint8_t> irt;
    auto append = [&irt](const std::vector<uint8_t>& entry) {
        irt.insert(irt.end(), entry.begin(), entry.end());
    };
    append(buildVapicIrte(0x600000ULL, true));
    append(buildVapicIrte(kForeignPage, false));
    append(buildVapicIrte(0x601000ULL, false));
    append(buildVapicIrte(0x602000ULL, false, true));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kIrtPa, std::move(irt));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.allowVapicIrte = true;
    policy.vapicGuestOwned = true;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::IrteSysMgtFlag));
    EXPECT_TRUE(hasCode(*device, ErrorCode::IrteGuestOwnerViolation));
    EXPECT_TRUE(hasCode(*device, ErrorCode::IrtePassThroughFlag));
}

TEST_CASE(PermissionIntersectionRemovesWrite) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);

    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(kL2TablePa, true, true, false, 2));
    std::vector<uint8_t> level2(4096, 0);
    putLe64(level2, 0, makePte(0x1000ULL, true, true, true, 0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));
    image.addBlock(kL2TablePa, std::move(level2));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policy.writeProhibitedRanges = {
        PhysicalRange{0x1000ULL, 0x1FFFULL, true, false}};
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(report.ok());
    EXPECT_EQ(device->reachableRanges.size(), 1u);
    EXPECT_TRUE(device->reachableRanges[0].readable);
    EXPECT_TRUE(!device->reachableRanges[0].writable);
}

TEST_CASE(BitmapExpandsToMergedRanges) {
    const uint8_t bitmap[] = {0x07, 0x00, 0x80};
    BitmapView view;
    view.data = bitmap;
    view.byteLength = sizeof(bitmap);
    view.baseAddress = 0x400000ULL;
    view.pageShift = 12;
    std::vector<PhysicalRange> ranges = bitmapToRanges(view);
    EXPECT_EQ(ranges.size(), 2u);
    EXPECT_EQ(ranges[0].base, 0x400000ULL);
    EXPECT_EQ(ranges[0].limit, 0x402FFFULL);
    EXPECT_EQ(ranges[1].base, 0x417000ULL);
    EXPECT_EQ(ranges[1].limit, 0x417FFFULL);
}

TEST_CASE(ReachableRangesMergeDeterministically) {
    // Two distinct 4 KiB leaves (lowest address set bit at position 12) in a
    // single-level table. The report must present them in deterministic base
    // order with the per-entry permissions preserved.
    DteBuilder dte = validDte().mode(0).rootPointer(kRootTablePa);
    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0, makePte(0x3000ULL, true, true, false, 0));
    putLe64(root, 8, makePte(0x5000ULL, true, false, true, 0));

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policy.ownedRanges = {
        PhysicalRange{0x3000ULL, 0x3FFFULL, true, true},
        PhysicalRange{0x5000ULL, 0x5FFFULL, true, true}};
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(report.ok());
    EXPECT_EQ(device->reachableRanges.size(), 2u);
    EXPECT_EQ(device->reachableRanges[0].base, 0x3000ULL);
    EXPECT_TRUE(device->reachableRanges[0].readable);
    EXPECT_TRUE(!device->reachableRanges[0].writable);
    EXPECT_EQ(device->reachableRanges[1].base, 0x5000ULL);
    EXPECT_TRUE(!device->reachableRanges[1].readable);
    EXPECT_TRUE(device->reachableRanges[1].writable);
}

TEST_CASE(NonResidentTableRaisesReadFault) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);
    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes); // no page-table block

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    VerificationReport report =
        Verifier(image, policies)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::PteReadFault));
}

TEST_CASE(StrictIgnoredBitsAreRejected) {
    DteBuilder dte = validDte().mode(2).rootPointer(kRootTablePa);
    std::vector<uint8_t> root(4096, 0);
    putLe64(root, 0,
            makePte(0x1000ULL, true, true, true, 0) |
                (uint64_t{1} << 55)); // architecturally ignored high bit

    FlatMemoryImage image;
    image.addBlock(kDeviceTablePa, dte.bytes);
    image.addBlock(kRootTablePa, std::move(root));

    std::map<uint16_t, DevicePolicy> policies;
    DevicePolicy policy = basePolicy();
    policy.irteCount = 0;
    policies[0] = policy;

    Config config;
    config.checkIgnoredBits = true;
    VerificationReport report =
        Verifier(image, policies, config)
            .verify(DeviceTableImage{kDeviceTablePa, 1});
    const DeviceReport* device = findReport(report, 0);
    EXPECT_TRUE(hasCode(*device, ErrorCode::PteReservedBitSet));
}

int main() {
    return TestRegistry::instance().run();
}

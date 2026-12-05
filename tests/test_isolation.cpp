#include "xmpu_xppu/isolation.hpp"

#include <iostream>

namespace {

int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << __FILE__ << ':' << __LINE__                           \
                      << ": check failed: " #condition << '\n';                \
            ++failures;                                                        \
        }                                                                      \
    } while (false)

xmpu_xppu::AxiTransaction readTx(std::uint64_t address, std::uint16_t smid,
                                 bool secure = true, std::uint32_t bytes = 4U)
{
    return xmpu_xppu::AxiTransaction{address, bytes, smid, false, secure};
}

xmpu_xppu::AxiTransaction writeTx(std::uint64_t address, std::uint16_t smid,
                                  bool secure = true, std::uint32_t bytes = 4U)
{
    return xmpu_xppu::AxiTransaction{address, bytes, smid, true, secure};
}

xmpu_xppu::XmpuRegion region(std::uint64_t start, std::uint64_t end,
                             std::uint16_t smid = 0U,
                             std::uint16_t smidMask = 0U)
{
    xmpu_xppu::XmpuRegion value{};
    value.start = start;
    value.end = end;
    value.smid = smid;
    value.smidMask = smidMask;
    value.enable = true;
    value.rdAllowed = true;
    value.wrAllowed = true;
    return value;
}

void testRegisterEncoding()
{
    xmpu_xppu::XmpuControl control{};
    control.defWrAllowed = true;
    control.align1Mb = true;
    control.poisonEn = true;

    const std::uint32_t word = xmpu_xppu::encodeXmpuControl(control);
    CHECK((word & xmpu_xppu::kXmpuCtrlDefWrAllowed) != 0U);
    CHECK((word & xmpu_xppu::kXmpuCtrlDefRdAllowed) == 0U);
    CHECK((word & xmpu_xppu::kXmpuCtrlAlignCfg) != 0U);
    CHECK((word & xmpu_xppu::kXmpuCtrlPoisonEn) != 0U);
    CHECK(xmpu_xppu::decodeXmpuControl(word).align1Mb);

    xmpu_xppu::XmpuRegion value =
        region(0x100000U, 0x101000U, 0x2A5U, 0x3FFU);
    value.strictChecking = true;
    value.nsCheckType = true;
    const std::uint32_t configWord =
        xmpu_xppu::encodeXmpuRegionConfig(value);
    CHECK((configWord & xmpu_xppu::kXmpuRegionEnable) != 0U);
    CHECK((configWord & xmpu_xppu::kXmpuRegionStrictChecking) != 0U);
    CHECK(xmpu_xppu::encodeXmpuMaster(0x155U, 0x2AAU) ==
          (0x155U | (0x2AAU << 10U)));

    CHECK(xmpu_xppu::apertureSizeBytes(xmpu_xppu::ApertureSize::kb32) ==
          32U * 1024U);
    CHECK(xmpu_xppu::apertureSizeBytes(xmpu_xppu::ApertureSize::mb512) ==
          std::uint64_t{512} * 1024U * 1024U);
}

void testXmpuSmidMaskAndDefaultPolicy()
{
    xmpu_xppu::Xmpu unit;
    xmpu_xppu::XmpuControl control{};
    control.poisonEn = true;
    CHECK(unit.writeControl(control).accepted);

    xmpu_xppu::XmpuRegion masked =
        region(0x100000U, 0x100FFFU, 0x050U, 0x0F0U);
    CHECK(unit.writeRegion(0U, masked).accepted);

    const auto matched = unit.arbitrate(readTx(0x100200U, 0x053U));
    CHECK(matched.allowed);
    CHECK(matched.checkedSegments == 1U);

    const auto mismatched = unit.arbitrate(readTx(0x100200U, 0x060U));
    CHECK(!mismatched.allowed);
    CHECK(mismatched.reason == xmpu_xppu::FaultKind::readDenied);
    CHECK((unit.status().isr & xmpu_xppu::kXmpuIsrPermission) != 0U);
    CHECK(unit.status().faultSmid == 0x060U);

    control.defRdAllowed = true;
    CHECK(unit.writeControl(control).accepted);
    CHECK(unit.arbitrate(readTx(0x200000U, 0x060U)).allowed);
    control.defWrAllowed = false;
    CHECK(unit.writeControl(control).accepted);
    CHECK(!unit.arbitrate(writeTx(0x200000U, 0x060U)).allowed);

    CHECK(!unit.writeRegionMaster(0U, 0x400U, 0x3FFU).accepted);
}

void testXmpuSecurityAndPriority()
{
    xmpu_xppu::Xmpu unit;
    xmpu_xppu::XmpuRegion nsRegion =
        region(0x400000U, 0x400FFFU);
    nsRegion.regionNs = true;
    nsRegion.nsCheckType = true;
    CHECK(unit.writeRegion(0U, nsRegion).accepted);

    CHECK(unit.arbitrate(readTx(0x400100U, 0U, false)).allowed);
    const auto secureIntoNs =
        unit.arbitrate(readTx(0x400100U, 0U, true));
    CHECK(!secureIntoNs.allowed);
    CHECK(secureIntoNs.reason ==
          xmpu_xppu::FaultKind::securityViolation);

    xmpu_xppu::XmpuRegion secureRegion =
        region(0x401000U, 0x401FFFU);
    secureRegion.regionNs = false;
    secureRegion.nsCheckType = true;
    CHECK(unit.writeRegion(1U, secureRegion).accepted);
    CHECK(unit.arbitrate(readTx(0x401100U, 0U, true)).allowed);
    const auto nsIntoSecure =
        unit.arbitrate(readTx(0x401100U, 0U, false));
    CHECK(!nsIntoSecure.allowed);
    CHECK(nsIntoSecure.reason ==
          xmpu_xppu::FaultKind::securityViolation);

    xmpu_xppu::Xmpu priority;
    CHECK(priority.writeRegion(0U,
            region(0x500000U, 0x500FFFU, 0U, 0U)).accepted);
    xmpu_xppu::XmpuRegion denyHigher =
        region(0x500000U, 0x500FFFU, 0U, 0U);
    denyHigher.rdAllowed = false;
    denyHigher.wrAllowed = false;
    CHECK(priority.writeRegion(1U, denyHigher).accepted);
    const auto deniedByPriority =
        priority.arbitrate(readTx(0x500100U, 0U));
    CHECK(!deniedByPriority.allowed);
    CHECK(deniedByPriority.reason ==
          xmpu_xppu::FaultKind::readDenied);
}

void testStrictOverlapConflict()
{
    xmpu_xppu::Xmpu unit;
    xmpu_xppu::XmpuControl control{};
    control.poisonEn = true;
    CHECK(unit.writeControl(control).accepted);
    CHECK(unit.writeRegion(0U,
          region(0x600000U, 0x600FFFU, 0U, 0U)).accepted);
    xmpu_xppu::XmpuRegion strict =
        region(0x600000U, 0x600FFFU, 0U, 0U);
    strict.strictChecking = true;
    CHECK(unit.writeRegion(1U, strict).accepted);

    const auto result = unit.arbitrate(readTx(0x600100U, 0U));
    CHECK(!result.allowed);
    CHECK(result.reason == xmpu_xppu::FaultKind::strictOverlap);
    CHECK((unit.status().isr & xmpu_xppu::kXmpuIsrStrictConflict) != 0U);
    CHECK(result.poisoned);

    const auto validation = unit.validateConfig();
    CHECK(!validation.valid);
    CHECK(validation.reason == xmpu_xppu::FaultKind::strictOverlap);
    CHECK(validation.first == 1U);
    CHECK(validation.second == 0U);
}

void testXmpuAlignmentAndRegisterLock()
{
    xmpu_xppu::Xmpu unit;
    xmpu_xppu::XmpuRegion misaligned =
        region(0x700010U, 0x700FFFU);
    CHECK(!unit.writeRegion(0U, misaligned).accepted);
    CHECK(unit.region(0U)->enable == false);
    CHECK(!unit.writeRegion(0U,
          region(0x700000U, 0x600FFFU)).accepted);

    xmpu_xppu::XmpuControl oneMb{};
    oneMb.align1Mb = true;
    CHECK(unit.writeControl(oneMb).accepted);
    CHECK(!unit.writeRegion(0U,
          region(0x700000U, 0x700FFFU)).accepted);
    CHECK(unit.writeRegion(0U,
          region(0x700000U, 0x7FFFFFU)).accepted);

    CHECK(unit.setRegWrDis().accepted);
    xmpu_xppu::XmpuRegion replacement =
        region(0x800000U, 0x8FFFFFU);
    CHECK(!unit.writeRegion(0U, replacement).accepted);
    CHECK(unit.region(0U)->start == 0x700000U);
    CHECK(unit.region(0U)->end == 0x7FFFFFU);
    CHECK(!unit.writeRegionMaster(0U, 0x1U, 0x3FFU).accepted);
    CHECK(!unit.writeControl(xmpu_xppu::XmpuControl{}).accepted);
    CHECK((unit.status().isr & xmpu_xppu::kXmpuIsrLock) != 0U);
    unit.clearIsr();
    CHECK(unit.status().isr == 0U);
    CHECK(unit.regWrDis());
}

void testXmpuBurstAtomicity()
{
    xmpu_xppu::Xmpu unit;
    xmpu_xppu::XmpuControl control{};
    control.poisonEn = true;
    CHECK(unit.writeControl(control).accepted);
    CHECK(unit.writeRegion(0U,
          region(0xA00000U, 0xA00FFFU, 0U, 0U)).accepted);

    const auto crossing = unit.arbitrate(
        xmpu_xppu::AxiTransaction{0xA00FF0U, 0x20U, 0U, false, true});
    CHECK(!crossing.allowed);
    CHECK(crossing.error);
    CHECK(crossing.poisoned);
    CHECK(crossing.reason == xmpu_xppu::FaultKind::readDenied);
    CHECK(crossing.checkedSegments == 2U);
    CHECK(crossing.faultAddress == 0xA00FF0U);

    const auto overflow = unit.arbitrate(xmpu_xppu::AxiTransaction{
        xmpu_xppu::kAddress40Mask, 2U, 0U, false, true});
    CHECK(!overflow.allowed);
    CHECK(overflow.reason == xmpu_xppu::FaultKind::addressRange);
    CHECK(overflow.poisoned);

    xmpu_xppu::Xmpu adjacent;
    CHECK(adjacent.writeRegion(0U,
          region(0xA01000U, 0xA01FFFU, 0U, 0U)).accepted);
    CHECK(adjacent.writeRegion(1U,
          region(0xA02000U, 0xA02FFFU, 0U, 0U)).accepted);
    const auto legal = adjacent.arbitrate(
        xmpu_xppu::AxiTransaction{0xA01FF0U, 0x20U, 0U, false, true});
    CHECK(legal.allowed);
    CHECK(legal.checkedSegments == 2U);
}

void testXppuMasterMaskAndTz()
{
    xmpu_xppu::Xppu unit;
    CHECK(unit.writeControl(xmpu_xppu::XppuControl{}).accepted);
    CHECK(unit.configureMasterId(0U, 0x040U, 0x030U).accepted);
    CHECK(unit.programAperture(0U, 0x80000000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, true).accepted);

    CHECK(unit.arbitrate(readTx(0x80000010U, 0x045U, true)).allowed);
    CHECK(unit.arbitrate(readTx(0x80000010U, 0x045U, false)).allowed);

    xmpu_xppu::Xppu noTz;
    CHECK(noTz.configureMasterId(0U, 0x040U, 0x030U).accepted);
    CHECK(noTz.programAperture(0U, 0x81000000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, false).accepted);
    CHECK(noTz.arbitrate(readTx(0x81000010U, 0x045U, true)).allowed);
    const auto nsBlocked =
        noTz.arbitrate(readTx(0x81000010U, 0x045U, false));
    CHECK(!nsBlocked.allowed);
    CHECK(nsBlocked.reason ==
          xmpu_xppu::FaultKind::securityViolation);
    CHECK((noTz.status().isr & xmpu_xppu::kXppuIsrSecurity) != 0U);

    CHECK(!unit.programAperture(1U, 0x82000010U,
          xmpu_xppu::ApertureSize::kb32, 0x1U, true).accepted);
}

void testXppuParityTamper()
{
    xmpu_xppu::Xppu unit;
    xmpu_xppu::XppuControl control{};
    control.aperParityEn = true;
    CHECK(unit.writeControl(control).accepted);
    CHECK(unit.configureMasterId(0U, 0x120U, 0x3FFU).accepted);
    CHECK(unit.programAperture(0U, 0x90000000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, true).accepted);

    const auto clean = unit.arbitrate(readTx(0x90000010U, 0x120U));
    CHECK(clean.allowed);

    xmpu_xppu::XppuAperture tampered = *unit.aperture(0U);
    tampered.midPermissions ^= std::uint32_t{1} << 5U;
    CHECK(unit.writeAperture(0U, tampered).accepted);
    const auto aperFault = unit.arbitrate(readTx(0x90000010U, 0x120U));
    CHECK(!aperFault.allowed);
    CHECK(aperFault.reason == xmpu_xppu::FaultKind::apertureParity);
    CHECK((unit.status().isr & xmpu_xppu::kXppuIsrAperParity) != 0U);
    CHECK(unit.status().faultAddress == 0x90000010U);
    CHECK(unit.status().faultIndex == 0U);
    CHECK(unit.status().errStatus1 == 0x90000010U);

    unit.clearIsr();
    CHECK(unit.programAperture(0U, 0x90000000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, true).accepted);
    control.midParityEn = true;
    CHECK(unit.writeControl(control).accepted);
    xmpu_xppu::XppuMasterId master = *unit.masterId(0U);
    master.mid ^= 0x001U;
    CHECK(unit.writeMasterId(0U, master).accepted);
    const auto midFault = unit.arbitrate(readTx(0x90000010U, 0x120U));
    CHECK(!midFault.allowed);
    CHECK(midFault.reason == xmpu_xppu::FaultKind::masterParity);
    CHECK((unit.status().isr & xmpu_xppu::kXppuIsrMidParity) != 0U);
    CHECK(unit.status().faultIndex == 0U);
}

void testXppuBurstAndLock()
{
    xmpu_xppu::Xppu unit;
    CHECK(unit.configureMasterId(0U, 0x010U, 0x3FFU).accepted);
    CHECK(unit.programAperture(0U, 0xB0000000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, true).accepted);
    CHECK(unit.programAperture(1U, 0xB0008000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, false).accepted);

    const auto crossing = unit.arbitrate(
        xmpu_xppu::AxiTransaction{0xB0007FF0U, 0x20U, 0x010U, false, false});
    CHECK(!crossing.allowed);
    CHECK(crossing.reason ==
          xmpu_xppu::FaultKind::securityViolation);
    CHECK(crossing.checkedSegments == 2U);

    CHECK(unit.setRegWrDis().accepted);
    xmpu_xppu::XppuAperture replacement = *unit.aperture(0U);
    replacement.midPermissions = 0x000FFFFFU;
    CHECK(!unit.writeAperture(0U, replacement).accepted);
    CHECK(unit.aperture(0U)->midPermissions == 0x00000001U);
    CHECK(!unit.programAperture(0U, 0xB0000000U,
          xmpu_xppu::ApertureSize::kb32, 0x000FFFFFU, true).accepted);
    CHECK(!unit.configureMasterId(0U, 0x011U, 0x3FFU).accepted);
    CHECK(!unit.writeControl(xmpu_xppu::XppuControl{}).accepted);
    CHECK((unit.status().isr & xmpu_xppu::kXppuIsrLock) != 0U);
    unit.clearIsr();
    CHECK(unit.status().isr == 0U);
    CHECK(unit.regWrDis());
}

void testValidationAndParityHelpers()
{
    CHECK(xmpu_xppu::computeMasterParity(0U, 0U) == 0U);
    CHECK(xmpu_xppu::computeApertureParity(0U, false) == 0U);
    CHECK((xmpu_xppu::computeApertureParity(0U, true) & 0x10U) != 0U);
    CHECK(xmpu_xppu::computeApertureParity(1U, false) !=
          xmpu_xppu::computeApertureParity(1U, true));

    xmpu_xppu::Xppu unit;
    xmpu_xppu::XppuControl control{};
    control.aperParityEn = true;
    control.midParityEn = true;
    CHECK(unit.writeControl(control).accepted);
    CHECK(unit.validateConfig().valid);

    CHECK(unit.programAperture(0U, 0xC0000000U,
          xmpu_xppu::ApertureSize::kb32, 0x00000001U, true).accepted);
    CHECK(unit.programAperture(1U, 0xC0000000U,
          xmpu_xppu::ApertureSize::kb64, 0x00000001U, true).accepted);
    const auto overlap = unit.validateConfig();
    CHECK(!overlap.valid);
    CHECK(overlap.reason == xmpu_xppu::FaultKind::configConflict);

    const auto ambiguous =
        unit.arbitrate(readTx(0xC0001000U, 0x010U));
    CHECK(!ambiguous.allowed);
    CHECK(ambiguous.reason == xmpu_xppu::FaultKind::configConflict);
}

} // namespace

int main()
{
    testRegisterEncoding();
    testXmpuSmidMaskAndDefaultPolicy();
    testXmpuSecurityAndPriority();
    testStrictOverlapConflict();
    testXmpuAlignmentAndRegisterLock();
    testXmpuBurstAtomicity();
    testXppuMasterMaskAndTz();
    testXppuParityTamper();
    testXppuBurstAndLock();
    testValidationAndParityHelpers();

    if (failures != 0) {
        std::cerr << failures << " test check(s) failed\n";
        return 1;
    }
    std::cout << "all isolation tests passed\n";
    return 0;
}

#include "pku_audit/pku_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    }
}

void checkCode(const pku_audit::AuditReport& report, const char* code,
               bool expected, const char* file, int line) {
    const bool actual = report.count(code) > 0U;
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: code %s expected %s, findings=%zu\n",
                     file, line, code,
                     expected ? "present" : "absent",
                     report.findings().size());
    }
}

std::vector<std::uint8_t> bytes(
    std::initializer_list<std::uint8_t> values) {
    return std::vector<std::uint8_t>(values.begin(), values.end());
}

const int kProtectedPkeys[] = {3, 7};

pku_audit::TrampolinePolicy trampolinePolicy() {
    pku_audit::TrampolinePolicy policy;
    policy.protectedPkeys = kProtectedPkeys;
    policy.protectedPkeyCount = 2U;
    return policy;
}

pku_audit::StateMachinePolicy stateMachinePolicy() {
    pku_audit::StateMachinePolicy policy;
    policy.protectedPkeys = kProtectedPkeys;
    policy.protectedPkeyCount = 2U;
    return policy;
}

std::uint32_t denyMaskForProtected() {
    return pku_audit::accessDisableBit(3U) |
           pku_audit::writeDisableBit(3U) |
           pku_audit::accessDisableBit(7U) |
           pku_audit::writeDisableBit(7U);
}

}  // namespace

#define CHECK_TRUE(expr) checkTrue((expr), #expr, __FILE__, __LINE__)
#define CHECK_OK(report)                                              \
    checkTrue((report).ok(), #report ".ok()", __FILE__, __LINE__)
#define CHECK_CODE(report, code, expected) \
    checkCode((report), (code), (expected), __FILE__, __LINE__)

namespace {

void testPkruBitmap() {
    pku_audit::PkruRegister pkru;
    CHECK_TRUE(pkru.writable(3U));
    CHECK_TRUE(pkru.readable(3U));

    pkru.setWriteDisable(3U);
    CHECK_TRUE(pkru.writeDisabled(3U));
    CHECK_TRUE(pkru.readable(3U));
    CHECK_TRUE(!pkru.writable(3U));

    pkru.setAccessDisable(3U);
    CHECK_TRUE(!pkru.readable(3U));
    CHECK_TRUE(!pkru.writable(3U));

    pku_audit::PkruRegister denied =
        pku_audit::PkruRegister::denyAll();
    CHECK_TRUE(denied.accessDisabled(0U));
    CHECK_TRUE(denied.writeDisabled(15U));
    CHECK_TRUE(denied.fullyDeniesAll(kProtectedPkeys, 2U));

    pku_audit::PkruRegister partial;
    partial.denyKey(3U);
    CHECK_TRUE(!partial.fullyDeniesAll(kProtectedPkeys, 2U));
}

void testCompliantTrampolineImmediate() {
    const std::uint32_t mask = denyMaskForProtected();
    std::vector<std::uint8_t> code = {
        0xB8U,
        static_cast<std::uint8_t>(mask & 0xFFU),
        static_cast<std::uint8_t>((mask >> 8) & 0xFFU),
        static_cast<std::uint8_t>((mask >> 16) & 0xFFU),
        static_cast<std::uint8_t>((mask >> 24) & 0xFFU),
        0x31U, 0xC9U,
        0x31U, 0xD2U,
        0x0FU, 0x01U, 0xEFU,
    };

    pku_audit::TrampolineResult result =
        pku_audit::auditTrampoline(code.data(), code.size(),
                                   trampolinePolicy());
    CHECK_TRUE(result.wrpkruCount == 1U);
    CHECK_OK(result.report);

    pku_audit::ExecutableSegment segment{
        code.data(), code.size(),
        pku_audit::SegmentTrust::kTrusted, "trampoline"};
    pku_audit::AuditReport segmentReport =
        pku_audit::auditExecutableSegment(segment);
    CHECK_OK(segmentReport);
}

void testCompliantTrampolineCheckedBranch() {
    const std::uint32_t mask = denyMaskForProtected();
    const std::uint8_t b0 =
        static_cast<std::uint8_t>(mask & 0xFFU);
    const std::uint8_t b1 =
        static_cast<std::uint8_t>((mask >> 8) & 0xFFU);
    const std::uint8_t b2 =
        static_cast<std::uint8_t>((mask >> 16) & 0xFFU);
    const std::uint8_t b3 =
        static_cast<std::uint8_t>((mask >> 24) & 0xFFU);

    std::vector<std::uint8_t> code = {
        0x25U, b0, b1, b2, b3,
        0xA9U, b0, b1, b2, b3,
        0x74U, 0x02U,
        0x0FU, 0x0BU,
        0x33U, 0xC9U,
        0x33U, 0xD2U,
        0x0FU, 0x01U, 0xEFU,
    };

    pku_audit::TrampolineResult result =
        pku_audit::auditTrampoline(code.data(), code.size(),
                                   trampolinePolicy());
    CHECK_TRUE(result.wrpkruCount == 1U);
    CHECK_OK(result.report);
}

void testCompliantTrampolineNearBranchAndC7Form() {
    const std::uint32_t mask = denyMaskForProtected();
    const std::uint8_t b0 =
        static_cast<std::uint8_t>(mask & 0xFFU);
    const std::uint8_t b1 =
        static_cast<std::uint8_t>((mask >> 8) & 0xFFU);
    const std::uint8_t b2 =
        static_cast<std::uint8_t>((mask >> 16) & 0xFFU);
    const std::uint8_t b3 =
        static_cast<std::uint8_t>((mask >> 24) & 0xFFU);

    // C7 /0 MOV ECX, 0 and MOV EDX, 0; TEST + near JZ (0F 84) whose
    // fall-through is UD2; FS segment prefix before the TEST.
    std::vector<std::uint8_t> code = {
        0xC7U, 0xC1U, 0x00U, 0x00U, 0x00U, 0x00U,
        0xC7U, 0xC2U, 0x00U, 0x00U, 0x00U, 0x00U,
        0xB8U, b0, b1, b2, b3,
        0x64U,
        0xA9U, b0, b1, b2, b3,
        0x0FU, 0x84U, 0x06U, 0x00U, 0x00U, 0x00U,
        0x0FU, 0x0BU,
        0x0FU, 0x01U, 0xEFU,
    };

    pku_audit::TrampolineResult result =
        pku_audit::auditTrampoline(code.data(), code.size(),
                                   trampolinePolicy());
    CHECK_TRUE(result.wrpkruCount == 1U);
    CHECK_OK(result.report);
}

void testTrampolineRejectsMissingZeroes() {
    const std::uint32_t mask = denyMaskForProtected();
    const std::uint8_t b0 =
        static_cast<std::uint8_t>(mask & 0xFFU);
    const std::uint8_t b1 =
        static_cast<std::uint8_t>((mask >> 8) & 0xFFU);
    const std::uint8_t b2 =
        static_cast<std::uint8_t>((mask >> 16) & 0xFFU);
    const std::uint8_t b3 =
        static_cast<std::uint8_t>((mask >> 24) & 0xFFU);

    std::vector<std::uint8_t> missingEcx = {
        0xB8U, b0, b1, b2, b3,
        0x31U, 0xD2U,
        0x0FU, 0x01U, 0xEFU,
    };
    pku_audit::TrampolineResult result =
        pku_audit::auditTrampoline(missingEcx.data(), missingEcx.size(),
                                   trampolinePolicy());
    CHECK_CODE(result.report, pku_audit::codes::kTrEcxNonzero, true);
    CHECK_TRUE(!result.report.ok());

    std::vector<std::uint8_t> missingEdx = {
        0xB8U, b0, b1, b2, b3,
        0x31U, 0xC9U,
        0x0FU, 0x01U, 0xEFU,
    };
    result = pku_audit::auditTrampoline(missingEdx.data(),
                                        missingEdx.size(),
                                        trampolinePolicy());
    CHECK_CODE(result.report, pku_audit::codes::kTrEdxNonzero, true);

    std::vector<std::uint8_t> badMask = {
        0xB8U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x31U, 0xC9U,
        0x31U, 0xD2U,
        0x0FU, 0x01U, 0xEFU,
    };
    result = pku_audit::auditTrampoline(badMask.data(), badMask.size(),
                                        trampolinePolicy());
    CHECK_CODE(result.report, pku_audit::codes::kTrEaxMask, true);

    std::vector<std::uint8_t> noEax = {
        0x31U, 0xC9U,
        0x31U, 0xD2U,
        0x0FU, 0x01U, 0xEFU,
    };
    result = pku_audit::auditTrampoline(noEax.data(), noEax.size(),
                                        trampolinePolicy());
    CHECK_CODE(result.report,
               pku_audit::codes::kTrEaxUnvalidated, true);

    std::vector<std::uint8_t> danglingCheck = {
        0xA9U, b0, b1, b2, b3,
        0x90U,
        0x31U, 0xC9U,
        0x31U, 0xD2U,
        0x0FU, 0x01U, 0xEFU,
    };
    result = pku_audit::auditTrampoline(danglingCheck.data(),
                                        danglingCheck.size(),
                                        trampolinePolicy());
    CHECK_CODE(result.report, pku_audit::codes::kTrEaxCheck, true);

    std::vector<std::uint8_t> noWrpkru = bytes({0x90U, 0xC3U});
    result = pku_audit::auditTrampoline(noWrpkru.data(),
                                        noWrpkru.size(),
                                        trampolinePolicy());
    CHECK_CODE(result.report, pku_audit::codes::kTrNoWrPkru, true);
}

void testMidInstructionHiddenWrpkruGadget() {
    // The 0F 01 EF bytes appear inside another instruction's encoding;
    // byte-at-a-time scanning must still locate it at offset 1.
    std::vector<std::uint8_t> gadget = {
        0x81U, 0x0FU, 0x01U, 0xEFU, 0x7FU, 0x90U,
    };
    std::vector<pku_audit::CodeMatch> matches =
        pku_audit::scanExecutableBytes(gadget.data(), gadget.size());
    bool foundWrpkru = false;
    for (const pku_audit::CodeMatch& match : matches) {
        if (match.kind == pku_audit::CodeMatchKind::kWrPkru &&
            match.offset == 1U) {
            foundWrpkru = true;
        }
    }
    CHECK_TRUE(foundWrpkru);

    pku_audit::ExecutableSegment segment{
        gadget.data(), gadget.size(),
        pku_audit::SegmentTrust::kUntrusted, "plugin-x"};
    pku_audit::AuditReport report =
        pku_audit::auditExecutableSegment(segment);
    CHECK_CODE(report, pku_audit::codes::kScanWrPkru, true);
    CHECK_TRUE(!report.ok());
}

void testXrstorImplicitBypass() {
    // 0F AE 2F = XRSTOR QWORD PTR [RDI]
    std::vector<std::uint8_t> xrstor = {
        0x90U, 0x0FU, 0xAEU, 0x2FU, 0xC3U,
    };
    pku_audit::ExecutableSegment segmentA{
        xrstor.data(), xrstor.size(),
        pku_audit::SegmentTrust::kUntrusted, "plugin-a"};
    pku_audit::AuditReport reportA =
        pku_audit::auditExecutableSegment(segmentA);
    CHECK_CODE(reportA, pku_audit::codes::kScanXrstor, true);
    CHECK_TRUE(!reportA.ok());

    // 0F 01 5F 00 = XRSTORS QWORD PTR [RDI]
    std::vector<std::uint8_t> xrstors = {
        0x90U, 0x0FU, 0x01U, 0x5FU, 0x00U, 0xC3U,
    };
    pku_audit::ExecutableSegment segmentB{
        xrstors.data(), xrstors.size(),
        pku_audit::SegmentTrust::kUntrusted, "plugin-b"};
    pku_audit::AuditReport reportB =
        pku_audit::auditExecutableSegment(segmentB);
    CHECK_CODE(reportB, pku_audit::codes::kScanXrstors, true);
    CHECK_TRUE(!reportB.ok());

    pku_audit::ExecutableSegment trusted{
        xrstor.data(), xrstor.size(),
        pku_audit::SegmentTrust::kTrusted, "trampoline"};
    pku_audit::AuditReport trustedReport =
        pku_audit::auditExecutableSegment(trusted);
    CHECK_CODE(trustedReport, pku_audit::codes::kScanXrstor, true);
}

void testRdpkruDetectedInUntrustedSegment() {
    std::vector<std::uint8_t> code = {
        0x90U, 0x0FU, 0x01U, 0xEEU, 0xC3U,
    };
    pku_audit::ExecutableSegment segment{
        code.data(), code.size(),
        pku_audit::SegmentTrust::kUntrusted, "plugin-c"};
    pku_audit::AuditReport report =
        pku_audit::auditExecutableSegment(segment);
    CHECK_CODE(report, pku_audit::codes::kScanRdPkru, true);
    CHECK_TRUE(!report.ok());
}

void testSensitiveRegionOnPkeyZero() {
    std::vector<pku_audit::VmaRegion> regions;
    regions.push_back(pku_audit::VmaRegion{
        0x70000000U, 0x70001000U, 0,
        pku_audit::RegionKind::kKeyMaterial,
        true, true, false});
    regions.push_back(pku_audit::VmaRegion{
        0x71000000U, 0x71001000U, 0,
        pku_audit::RegionKind::kUntrustedCode,
        true, false, true});

    pku_audit::AuditReport report =
        pku_audit::auditVmaTable(regions);
    CHECK_CODE(report, pku_audit::codes::kVmaSensitivePkey0, true);
    CHECK_TRUE(!report.ok());
}

void testSensitiveRegionWithoutPkey() {
    std::vector<pku_audit::VmaRegion> regions;
    regions.push_back(pku_audit::VmaRegion{
        0x70000000U, 0x70001000U, -1,
        pku_audit::RegionKind::kSensitiveData,
        true, true, false});
    pku_audit::AuditReport report =
        pku_audit::auditVmaTable(regions);
    CHECK_CODE(report, pku_audit::codes::kVmaSensitiveNoPkey, true);
}

void testSensitivePageSharedWithUntrusted() {
    std::vector<pku_audit::VmaRegion> regions;
    regions.push_back(pku_audit::VmaRegion{
        0x70000000U, 0x70002000U, 3,
        pku_audit::RegionKind::kKeyMaterial,
        true, true, false});
    regions.push_back(pku_audit::VmaRegion{
        0x70001000U, 0x70003000U, 4,
        pku_audit::RegionKind::kUntrustedStack,
        true, true, false});

    pku_audit::AuditReport report =
        pku_audit::auditVmaTable(regions);
    CHECK_CODE(report, pku_audit::codes::kVmaPageShare, true);
}

void testSensitivePkeySharedWithUntrusted() {
    std::vector<pku_audit::VmaRegion> regions;
    regions.push_back(pku_audit::VmaRegion{
        0x70000000U, 0x70001000U, 5,
        pku_audit::RegionKind::kSensitiveData,
        true, true, false});
    regions.push_back(pku_audit::VmaRegion{
        0x71000000U, 0x71001000U, 5,
        pku_audit::RegionKind::kUntrustedCode,
        true, false, true});

    pku_audit::AuditReport report =
        pku_audit::auditVmaTable(regions);
    CHECK_CODE(report, pku_audit::codes::kVmaPkeyShare, true);
}

void testUnalignedAndWrappingVma() {
    std::vector<pku_audit::VmaRegion> unaligned;
    unaligned.push_back(pku_audit::VmaRegion{
        0x70000010U, 0x70001000U, 3,
        pku_audit::RegionKind::kKeyMaterial,
        true, true, false});
    pku_audit::AuditReport alignmentReport =
        pku_audit::auditVmaTable(unaligned);
    CHECK_CODE(alignmentReport, pku_audit::codes::kVmaAlign, true);

    std::vector<pku_audit::VmaRegion> wrapping;
    wrapping.push_back(pku_audit::VmaRegion{
        0xFFFFFFFFFFFFF000ULL, 0x0000000000001000ULL, 3,
        pku_audit::RegionKind::kKeyMaterial,
        true, true, false});
    pku_audit::AuditReport wrapReport =
        pku_audit::auditVmaTable(wrapping);
    CHECK_CODE(wrapReport, pku_audit::codes::kVmaWrap, true);

    std::vector<pku_audit::VmaRegion> badRange;
    badRange.push_back(pku_audit::VmaRegion{
        16U, 3, 0,
        pku_audit::RegionKind::kOther, true, false, false});
    pku_audit::AuditReport rangeReport =
        pku_audit::auditVmaTable(badRange);
    CHECK_CODE(rangeReport, pku_audit::codes::kVmaWrap, true);

    std::vector<pku_audit::VmaRegion> badPkey;
    badPkey.push_back(pku_audit::VmaRegion{
        0x70000000U, 0x70001000U, 16,
        pku_audit::RegionKind::kOther, true, false, false});
    pku_audit::AuditReport pkeyReport =
        pku_audit::auditVmaTable(badPkey);
    CHECK_CODE(pkeyReport, pku_audit::codes::kVmaPkeyRange, true);
}

void testCompliantVmaTable() {
    std::vector<pku_audit::VmaRegion> regions;
    regions.push_back(pku_audit::VmaRegion{
        0x70000000U, 0x70001000U, 3,
        pku_audit::RegionKind::kKeyMaterial,
        true, true, false});
    regions.push_back(pku_audit::VmaRegion{
        0x70001000U, 0x70002000U, 7,
        pku_audit::RegionKind::kSensitiveData,
        true, true, false});
    regions.push_back(pku_audit::VmaRegion{
        0x71000000U, 0x71001000U, 4,
        pku_audit::RegionKind::kUntrustedCode,
        true, false, true});
    regions.push_back(pku_audit::VmaRegion{
        0x72000000U, 0x72001000U, 0,
        pku_audit::RegionKind::kUntrustedStack,
        true, true, false});

    pku_audit::AuditReport report =
        pku_audit::auditVmaTable(regions);
    CHECK_OK(report);
}

void testCleanSegmentHasNoMatches() {
    std::vector<std::uint8_t> code = {
        0x48U, 0x89U, 0xF7U,  // MOV RDI, RSI
        0xB8U, 0x3CU, 0x00U, 0x00U, 0x00U,  // MOV EAX, 60
        0x0FU, 0x05U,        // SYSCALL
        0xC3U,               // RET
    };
    pku_audit::ExecutableSegment segment{
        code.data(), code.size(),
        pku_audit::SegmentTrust::kUntrusted, "clean"};
    pku_audit::AuditReport report =
        pku_audit::auditExecutableSegment(segment);
    CHECK_OK(report);
}

void testStateMachineFullDenyPasses() {
    pku_audit::PkruRegister after =
        pku_audit::PkruRegister::denyAll();
    pku_audit::DomainTransition transition{
        0U, pku_audit::Domain::kTrusted,
        pku_audit::Domain::kUntrusted,
        pku_audit::PkruRegister{}, after};
    pku_audit::AuditReport report =
        pku_audit::auditTransition(transition, stateMachinePolicy());
    CHECK_OK(report);
}

void testStateMachineWriteDisableOnlyLeaksReads() {
    // AD=0, WD=1 on every protected key: writes blocked, reads leak.
    pku_audit::PkruRegister after;
    for (int pkey : kProtectedPkeys) {
        after.setWriteDisable(static_cast<unsigned>(pkey));
    }

    pku_audit::DomainTransition transition{
        0U, pku_audit::Domain::kTrusted,
        pku_audit::Domain::kUntrusted,
        pku_audit::PkruRegister{}, after};
    pku_audit::AuditReport report =
        pku_audit::auditTransition(transition, stateMachinePolicy());
    CHECK_CODE(report, pku_audit::codes::kSmAdMiss, true);
    CHECK_CODE(report, pku_audit::codes::kSmWdMiss, false);
    CHECK_TRUE(after.readable(3U));
    CHECK_TRUE(!after.writable(3U));
}

void testStateMachineWriteLeakDetected() {
    pku_audit::PkruRegister after;
    for (int pkey : kProtectedPkeys) {
        after.setAccessDisable(static_cast<unsigned>(pkey));
    }
    // Clear WD on key 3: AD alone blocks both, but policy still requires
    // the explicit WD=1 belt-and-braces configuration.
    after.clearWriteDisable(3U);

    pku_audit::DomainTransition transition{
        0U, pku_audit::Domain::kTrusted,
        pku_audit::Domain::kUntrusted,
        pku_audit::PkruRegister{}, after};
    pku_audit::AuditReport report =
        pku_audit::auditTransition(transition, stateMachinePolicy());
    CHECK_CODE(report, pku_audit::codes::kSmWdMiss, true);
}

void testThreadStartAndSignalStackLeak() {
    pku_audit::PkruRegister parent;  // fully open parent domain

    pku_audit::PkruRegister leakyChild;
    // Key 3 stays fully open: the child inherits parent write permission.
    leakyChild.setAccessDisable(7U);
    leakyChild.setWriteDisable(7U);
    pku_audit::ThreadStartInfo thread{0U, parent, leakyChild};
    pku_audit::AuditReport threadReport =
        pku_audit::auditThreadStart(thread, stateMachinePolicy());
    CHECK_CODE(threadReport,
               pku_audit::codes::kSmChildAdMiss, true);
    CHECK_CODE(threadReport,
               pku_audit::codes::kSmChildWriteLeak, true);

    pku_audit::PkruRegister safeChild =
        pku_audit::PkruRegister::denyAll();
    pku_audit::ThreadStartInfo safeThread{1U, parent, safeChild};
    pku_audit::AuditReport safeReport =
        pku_audit::auditThreadStart(safeThread, stateMachinePolicy());
    CHECK_OK(safeReport);

    pku_audit::PkruRegister signalPkru;
    signalPkru.setAccessDisable(3U);
    signalPkru.setWriteDisable(3U);
    pku_audit::SignalAltStackInfo handler{
        0U, signalPkru, 0x7F000000U, 0x7F001000U};
    pku_audit::AuditReport signalReport =
        pku_audit::auditSignalAltStack(handler, stateMachinePolicy());
    CHECK_CODE(signalReport,
               pku_audit::codes::kSmSigAdMiss, true);
    CHECK_CODE(signalReport,
               pku_audit::codes::kSmSigWriteLeak, true);

    pku_audit::StateMachineInput input;
    input.threads.push_back(safeThread);
    input.signalHandlers.push_back(handler);
    pku_audit::AuditReport combined =
        pku_audit::auditStateMachine(input, stateMachinePolicy());
    CHECK_CODE(combined,
               pku_audit::codes::kSmSigWriteLeak, true);
}

void testProtectedPkeyZeroRejected() {
    static const int badKeys[] = {0, 3};
    pku_audit::StateMachinePolicy policy;
    policy.protectedPkeys = badKeys;
    policy.protectedPkeyCount = 2U;

    pku_audit::DomainTransition transition{
        0U, pku_audit::Domain::kTrusted,
        pku_audit::Domain::kUntrusted,
        pku_audit::PkruRegister{},
        pku_audit::PkruRegister::denyAll()};
    pku_audit::AuditReport report =
        pku_audit::auditTransition(transition, policy);
    CHECK_CODE(report, pku_audit::codes::kSmProtectedPkey0, true);
}

void testLibraryVersion() {
    CHECK_TRUE(pku_audit::libraryVersionNumber() == 10000);
    CHECK_TRUE(pku_audit::PkruRegister::denyAll().raw() ==
               0xFFFFFFFFU);
}

}  // namespace

int main() {
    testPkruBitmap();
    testCompliantTrampolineImmediate();
    testCompliantTrampolineCheckedBranch();
    testCompliantTrampolineNearBranchAndC7Form();
    testTrampolineRejectsMissingZeroes();
    testMidInstructionHiddenWrpkruGadget();
    testXrstorImplicitBypass();
    testRdpkruDetectedInUntrustedSegment();
    testSensitiveRegionOnPkeyZero();
    testSensitiveRegionWithoutPkey();
    testSensitivePageSharedWithUntrusted();
    testSensitivePkeySharedWithUntrusted();
    testUnalignedAndWrappingVma();
    testCompliantVmaTable();
    testCleanSegmentHasNoMatches();
    testStateMachineFullDenyPasses();
    testStateMachineWriteDisableOnlyLeaksReads();
    testStateMachineWriteLeakDetected();
    testThreadStartAndSignalStackLeak();
    testProtectedPkeyZeroRejected();
    testLibraryVersion();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

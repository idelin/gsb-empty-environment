#include "pku_audit/pku_audit.hpp"

#include <cstdio>
#include <vector>

int main() {
    using namespace pku_audit;

    // 1) VMA table: key material on dedicated pkey 3, plugin code on pkey 4.
    std::vector<VmaRegion> regions = {
        VmaRegion{0x70000000U, 0x70001000U, 3,
                  RegionKind::kKeyMaterial, true, true, false},
        VmaRegion{0x71000000U, 0x71001000U, 4,
                  RegionKind::kUntrustedCode, true, false, true},
    };
    AuditReport vmaReport = auditVmaTable(regions);

    // 2) Untrusted plugin bytes containing a hidden WRPKRU sequence.
    const std::vector<std::uint8_t> plugin = {
        0x81U, 0x0FU, 0x01U, 0xEFU, 0x7FU, 0xC3U};
    ExecutableSegment segment{plugin.data(), plugin.size(),
                              SegmentTrust::kUntrusted, "plugin"};
    AuditReport scanReport = auditExecutableSegment(segment);

    // 3) Domain switch: AD=1/WD=1 on every protected key.
    const int protectedPkeys[] = {3, 7};
    StateMachinePolicy policy;
    policy.protectedPkeys = protectedPkeys;
    policy.protectedPkeyCount = 2U;
    DomainTransition transition{
        0U, Domain::kTrusted, Domain::kUntrusted,
        PkruRegister{}, PkruRegister::denyAll()};
    AuditReport stateReport = auditTransition(transition, policy);

    for (const Finding& finding : scanReport.findings()) {
        std::printf("[%s] %s @%zu\n", finding.code.c_str(),
                    finding.message.c_str(), finding.offset);
    }

    const bool allOk = vmaReport.ok() && stateReport.ok() &&
                       scanReport.ok();
    std::printf("isolation audit %s (library %s)\n",
                allOk ? "passed" : "rejected", libraryVersion());
    return allOk ? 0 : 1;
}

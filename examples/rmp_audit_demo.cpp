// Integration demo: drives the RMP audit gate through one legitimate page
// lifecycle and replays the headline attacks. A VMM would call these same
// gate methods immediately before issuing RMPUPDATE / PVALIDATE /
// RMPADJUST to hardware.

#include "rmp_audit/rmp_auditor.hpp"

#include <cstdint>
#include <iostream>

using namespace rmp_audit;

namespace {

void report(const char* command, const AuditResult& result) {
    std::cout << (result.ok() ? "[ACCEPT] " : "[REJECT] ") << command
              << " -> " << status_name(result.code);
    if (!result.ok() && !result.detail.empty()) {
        std::cout << " | " << result.detail;
    }
    std::cout << '\n';
}

RmpEntry make_demo_entry(std::uint64_t pfn, std::uint32_t asid,
                         std::uint64_t gpa) {
    RmpEntry entry;
    entry.pfn = pfn;
    entry.asid = asid;
    entry.gpa = gpa;
    entry.assigned = true;
    entry.vmpl_perm[0] =
        static_cast<std::uint8_t>(kVmplPermRead | kVmplPermWrite);
    entry.vmpl_perm[1] =
        static_cast<std::uint8_t>(kVmplPermRead | kVmplPermWrite);
    entry.vmpl_perm[2] = kVmplPermRead;
    entry.vmpl_perm[3] = 0;
    return entry;
}

}  // namespace

int main() {
    RmpAuditor auditor;
    constexpr std::uint32_t kAsid = 1;
    constexpr std::uint64_t kPfn = 0x1000;
    constexpr std::uint64_t kGpa = 0x01000000ULL;

    std::cout << "== Legitimate lifecycle ==\n";
    RmpUpdateRequest assign;
    assign.op = RmpUpdateOp::Assign;
    assign.pfn = kPfn;
    assign.entry = make_demo_entry(kPfn, kAsid, kGpa);
    report("RMPUPDATE Assign 4KiB", auditor.rmp_update(assign));

    report("PVALIDATE validate",
           auditor.pvalidate(PvalidateRequest{kAsid, kGpa, true}));

    report("RMPADJUST VMPL0 tightens VMPL1 RW->R",
           auditor.rmp_adjust(
               RmpAdjustRequest{kAsid, kGpa, 0, 1, kVmplPermRead}));

    std::cout << "\n== Attack attempts (all must be rejected) ==\n";

    RmpEntry forged = make_demo_entry(0x2000, kAsid, 0x02000000ULL);
    forged.validated = true;  // Hypervisor trying to assert validation.
    RmpUpdateRequest forged_req;
    forged_req.pfn = 0x2000;
    forged_req.entry = forged;
    report("RMPUPDATE with forged Validated=1",
           auditor.rmp_update(forged_req));

    RmpUpdateRequest alias;
    alias.pfn = kPfn;
    alias.entry = make_demo_entry(kPfn, 2, 0x02001000ULL);
    report("RMPUPDATE same PFN to ASID 2 (alias)",
           auditor.rmp_update(alias));

    report("RMPADJUST VMPL3 self-escalation to RWX",
           auditor.rmp_adjust(
               RmpAdjustRequest{kAsid, kGpa, 3, 3,
                                static_cast<std::uint8_t>(
                                    kVmplPermRead | kVmplPermWrite |
                                    kVmplPermExec)}));

    RmpUpdateRequest remap;
    remap.pfn = kPfn;
    remap.entry = make_demo_entry(kPfn, 2, 0x02002000ULL);
    report("RMPUPDATE remap validated page without Guest revoke",
           auditor.rmp_update(remap));

    std::cout << "\n== Safe revocation and reclaim ==\n";
    report("PVALIDATE invalidate (Guest revoke)",
           auditor.pvalidate(PvalidateRequest{kAsid, kGpa, false}));
    RmpUpdateRequest reclaim;
    reclaim.op = RmpUpdateOp::Reclaim;
    reclaim.pfn = kPfn;
    report("RMPUPDATE Reclaim", auditor.rmp_update(reclaim));

    std::cout << "\nAuditor now tracks " << auditor.assigned_entry_count()
              << " assigned entries and " << auditor.covered_frame_count()
              << " covered frames.\n";
    return 0;
}

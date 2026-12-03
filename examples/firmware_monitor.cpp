// firmware_monitor.cpp - demonstrates embedding rme_gpt in a trusted firmware
// monitor (EL3) call path.
//
// The monitor builds a baseline GPT configuration, activates it through the
// verification gate (the library runs BEFORE any table write / GPC enable),
// and then routes runtime mapping requests through the same gate. Every
// rejected decision leaves the committed configuration untouched.

#include "rme_gpt/rme_gpt.hpp"

#include <iostream>
#include <string>

using namespace rme_gpt;

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& description) {
    if (condition) {
        std::cout << "[ok] " << description << '\n';
    } else {
        ++g_failures;
        std::cerr << "[FAIL] " << description << '\n';
    }
}

bool report_has_code(const Report& report, IssueCode code) {
    for (const Issue& issue : report.issues) {
        if (issue.code == code) return true;
    }
    return false;
}

// Simulated EL3 commit path: in real firmware this would program the L0/L1
// GPT entries, issue the required TLB/GPC maintenance and only then enable
// granule protection checks.
bool fake_commit_sink(const Plan& candidate, std::string& error) {
    std::cout << "[sink] committing GPT candidate: "
              << candidate.regions().size() << " mapping region(s), "
              << candidate.table_ranges().size() << " table range(s)\n";
    (void)error;
    return true;
}

Plan build_baseline() {
    Geometry geometry;
    geometry.granule = GranuleSize::KB4;
    geometry.l0_region = L0RegionSize::GiB1;
    geometry.protected_bytes = 4ULL * 1024 * 1024 * 1024;  // PPS = 4 GiB

    Plan plan(geometry);

    // L0 slot 0 [0, 1 GiB): single Root block covering EL3 monitor firmware
    // and the GPT table memory.
    plan.add_map(0x00000000ULL, 0x40000000ULL, Pas::Root,
                 MappingLevel::L0Block, MappingAttrs{},
                 "l0-slot0-root-monitor-block");

    // GPT L0/L1 table pages live at 1 MiB and must stay Root.
    plan.add_table_range(TableRange{0x00100000ULL, 0x00100000ULL,
                                    "gpt-table-memory"});

    // L0 slot 1 [1 GiB, 2 GiB): one Non-secure block.
    plan.add_map(0x40000000ULL, 0x40000000ULL, Pas::NonSecure,
                 MappingLevel::L0Block, MappingAttrs{},
                 "l0-slot1-ns-dram-block");

    // L0 slot 2 [2 GiB, 3 GiB): fine-grained L1 assignments.
    plan.add_map(0x80000000ULL, 0x08000000ULL, Pas::Secure,
                 MappingLevel::L1Page,
                 MappingAttrs{MemoryType::Normal, AccessMode::ReadWrite, true,
                              true},
                 "l1-secure-region");
    plan.add_map(0x88000000ULL, 0x08000000ULL, Pas::Realm,
                 MappingLevel::L1Page,
                 MappingAttrs{MemoryType::Normal, AccessMode::ReadWrite, true,
                              true},
                 "l1-realm-region");

    // L0 slot 3 [3 GiB, 4 GiB): one Non-secure block.
    plan.add_map(0xC0000000ULL, 0x40000000ULL, Pas::NonSecure,
                 MappingLevel::L0Block, MappingAttrs{},
                 "l0-slot3-ns-dram-block");

    return plan;
}

}  // namespace

int main() {
    std::cout << "rme_gpt firmware monitor integration demo (library "
              << kLibraryVersion << ")\n\n";

    MonitorGate gate(build_baseline().geometry(), Policy::rme_default(),
                     fake_commit_sink);

    // 1) Boot-time activation of the baseline table configuration.
    Decision baseline = gate.activate(build_baseline(),
                                      Principal::MonitorEl3);
    std::cout << baseline.report.format_text();
    expect(baseline.accepted, "baseline GPT configuration passes verification");
    expect(gate.has_committed(), "gate holds a committed baseline");
    const std::size_t baseline_regions = gate.committed().regions().size();

    // 2) Attack: program a Realm granule inside the Root L0 block. This is a
    //    cross-level (block vs page) alias of the same physical granule.
    Region cross_level_attack;
    cross_level_attack.base = 0x00100000ULL;
    cross_level_attack.size = 0x1000ULL;
    cross_level_attack.pas = Pas::Realm;
    cross_level_attack.level = MappingLevel::L1Page;
    cross_level_attack.origin = "malicious-realm-inside-root-block";
    Decision blocked_cross = gate.submit(cross_level_attack,
                                         Principal::MonitorEl3);
    std::cout << "--- attempt: Realm page inside Root L0 block ---\n";
    std::cout << blocked_cross.report.format_text();
    expect(!blocked_cross.accepted,
           "cross-level Root-block/Realm-page alias is blocked");
    expect(report_has_code(blocked_cross.report,
                           IssueCode::CrossLevelAlias),
           "report contains cross-level-alias");
    expect(gate.committed().regions().size() == baseline_regions,
           "committed configuration unchanged after rejection");

    // 3) Attack: overlap a Secure L1 region with a Realm granule.
    Region domain_attack;
    domain_attack.base = 0x80001000ULL;
    domain_attack.size = 0x1000ULL;
    domain_attack.pas = Pas::Realm;
    domain_attack.level = MappingLevel::L1Page;
    domain_attack.origin = "realm-granule-inside-secure";
    Decision blocked_domain = gate.submit(domain_attack,
                                           Principal::MonitorEl3);
    std::cout << "--- attempt: Realm granule inside Secure region ---\n";
    std::cout << blocked_domain.report.format_text();
    expect(!blocked_domain.accepted,
           "Secure/Realm granule overlap is blocked");
    expect(report_has_code(blocked_domain.report,
                           IssueCode::DomainOverlap),
           "report contains domain-overlap");

    // 4) Authorization: a Normal-world caller cannot program a Non-secure
    //    mapping through the monitor policy (only EL3 monitor may edit GPT).
    Region ns_request;
    ns_request.base = 0x90000000ULL;
    ns_request.size = 0x1000ULL;
    ns_request.pas = Pas::NonSecure;
    ns_request.level = MappingLevel::L1Page;
    ns_request.origin = "normal-world-smc-request";
    Decision blocked_caller = gate.submit(ns_request,
                                          Principal::NonSecureWorld);
    std::cout << "--- attempt: Non-secure caller edits GPT ---\n";
    std::cout << blocked_caller.report.format_text();
    expect(!blocked_caller.accepted,
           "non-monitor caller is denied by authorization policy");
    expect(report_has_code(blocked_caller.report,
                           IssueCode::AuthorizationDenied),
           "report contains authorization-denied");

    // 5) Legitimate runtime transition: monitor assigns a fresh granule to
    //    Realm in the unused tail of L0 slot 2.
    Region valid_realm;
    valid_realm.base = 0x90000000ULL;
    valid_realm.size = 0x1000ULL;
    valid_realm.pas = Pas::Realm;
    valid_realm.level = MappingLevel::L1Page;
    valid_realm.origin = "legitimate-realm-granule-add";
    Decision accepted = gate.submit(valid_realm, Principal::MonitorEl3);
    std::cout << "--- attempt: legitimate monitor Realm mapping ---\n";
    std::cout << accepted.report.format_text();
    expect(accepted.accepted, "valid monitor submission is accepted");
    expect(gate.committed().regions().size() == baseline_regions + 1,
           "committed configuration includes the accepted mapping");

    std::cout << "\n[demo] " << (g_failures == 0 ? "EXAMPLE_OK" : "EXAMPLE_FAILED")
              << " (" << g_failures << " expectation failure(s))\n";
    return g_failures == 0 ? 0 : 1;
}

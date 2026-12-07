// host_integration.cpp - demonstrates in-process host integration of the
// arc::secure_shield verification library: load a register snapshot, register
// secure entry gateways, and replay a firmware access/control trace.
//
// Exit code 0 means every modeled policy expectation matched.
#include "arc/secure_shield.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

using namespace arc::secure_shield;

namespace {

int failures = 0;

void expect(bool condition, const std::string& label, const Decision& decision) {
    std::cout << (condition ? "  [PASS] " : "  [FAIL] ") << label << " -> "
              << (decision.allowed ? "ALLOW" : "DENY(" +
                                        std::string(toString(decision.reason)) + ")")
              << " (" << decision.detail << ")\n";
    if (!condition) {
        ++failures;
    }
}

std::uint32_t rdb_word(std::uint32_t base, bool enable) {
    return (base & reg::RDB_BASE_MASK) | (enable ? reg::RDB_ENABLE : 0u);
}

std::uint32_t rdp_word(std::uint64_t size, const PermissionBits& perms, bool secure) {
    std::uint32_t word = encodeSizeCode(size).value_or(0) & reg::RDP_SIZE_CODE_MASK;
    word |= perms.toRdpBits();
    if (secure) word |= reg::RDP_SECURE;
    return word;
}

} // namespace

int main() {
    std::cout << "ARC v2 MPU / SecureShield host verification demo\n";
    std::cout << "================================================\n";

    // Build the register snapshot a host verifier would read from the target.
    RegisterImage image;
    image.region_count = 4;

    // Region 0: normal user code+data in low flash/RAM (1 MiB), UR+UW+UE.
    image.rdb[0] = rdb_word(0x00000000u, true);
    image.rdp[0] = rdp_word(0x00100000ull, PermissionBits::userAll(), false);

    // Region 1: secure kernel code (64 KiB at 0x10000000), S=1, KR+KE.
    image.rdb[1] = rdb_word(0x10000000u, true);
    image.rdp[1] = rdp_word(0x00010000ull,
                            PermissionBits{true, false, true, false, false, false},
                            true);

    // Region 2: secure kernel data (4 KiB at 0x20000000), S=1, KR+KW.
    image.rdb[2] = rdb_word(0x20000000u, true);
    image.rdp[2] = rdp_word(0x00001000ull,
                            PermissionBits{true, true, false, false, false, false},
                            true);

    // Region 3: a smaller normal region overlapping region 0 to demonstrate
    // minimum-number priority (region 0 wins in the overlap).
    image.rdb[3] = rdb_word(0x00000000u, true);
    image.rdp[3] = rdp_word(0x00001000ull, PermissionBits::none(), false);

    // MPU_EN: MPU enabled; background gives normal user read on shared space.
    image.mpu_en = reg::MPU_EN_ENABLE |
                   PermissionBits{false, false, false, true, false, false}.toMpuEnBits();
    image.aux_sec_stat = 0; // boot in normal state, SSC=0

    ConfigReport report = parseRegisterImage(image);
    if (!report.ok()) {
        std::cerr << "Configuration rejected:\n";
        for (const ConfigIssue& issue : report.issues) {
            std::cerr << "  - " << issue.message << '\n';
        }
        return EXIT_FAILURE;
    }
    std::cout << "Register snapshot validated: " << report.config.region_count
              << " regions, MPU enabled, initial SSC=0\n\n";

    SecureShieldMonitor monitor(std::move(report));
    monitor.registerGateway(Gateway{0x10000000u, 0x10000000u, "secure_reset"});

    std::cout << "[trace] normal-world accesses (SSC=0)\n";

    // 1. Normal user read inside region 0: allowed (region 0 is the min winner).
    Decision d1 = monitor.access(0x00001234u, 4, AccessKind::Read, Privilege::User);
    expect(d1.allowed, "user read normal flash @0x1234", d1);

    // 2. Region 3 overlaps region 0 but has no permissions; region 0 (number 0)
    //    wins, so the access is still allowed by region 0's UR.
    Decision d2 = monitor.access(0x00000F00u, 1, AccessKind::Read, Privilege::User);
    expect(d2.allowed, "overlap @0xF00 min-number region 0 wins", d2);

    // 3. Normal user write into the secure data region: blocked by S gate.
    Decision d3 = monitor.access(0x20000100u, 4, AccessKind::Write, Privilege::User);
    expect(!d3.allowed, "user write secure data @0x20000100", d3);

    // 4. Unaligned word write crossing the secure data page boundary.
    Decision d4 = monitor.access(0x20000FFEu, 4, AccessKind::Write, Privilege::Kernel);
    expect(d4.reason == DenyReason::UnalignedBoundaryCrossing,
           "unaligned word crossing secure boundary @0x20000FFE", d4);

    // 5. Arbitrary jump into the middle of secure code: blocked.
    Decision d5 = monitor.jump(0x10001000u, Privilege::User);
    expect(d5.reason == DenyReason::SecureMidSegmentJump,
           "jump to secure code mid-segment @0x10001000", d5);

    // 6. Normal state cannot rewrite AUX_SEC_STAT to set SSC itself.
    Decision d6 = monitor.writeSecStat(reg::SEC_STAT_SSC, Privilege::Kernel);
    expect(d6.reason == DenyReason::SecureRegisterWriteDenied,
           "direct AUX_SEC_STAT write from normal state", d6);

    std::cout << "\n[trace] sanctioned cross-domain call\n";

    // 7. The only legal Normal->Secure transition: the registered gateway.
    Decision call = monitor.callGateway(0x10000000u, Privilege::User);
    expect(call.allowed && call.cross_domain_transition &&
               monitor.state() == SecurityState::Secure,
           "registered gateway call @0x10000000 raises SSC", call);

    // 8. Secure kernel code/data access now permitted.
    Decision d8 = monitor.access(0x20000100u, 4, AccessKind::Write, Privilege::Kernel);
    expect(d8.allowed, "secure kernel write secure data @0x20000100", d8);
    Decision d9 = monitor.jump(0x10000200u, Privilege::Kernel);
    expect(d9.allowed, "secure kernel fetch @0x10000200", d9);

    std::cout << "\nEvent log: " << monitor.eventLog().size()
              << " decisions recorded for host review\n";

    if (failures == 0) {
        std::cout << "\nAll host integration expectations matched.\n";
        return EXIT_SUCCESS;
    }
    std::cerr << "\n" << failures << " integration expectation(s) failed.\n";
    return EXIT_FAILURE;
}

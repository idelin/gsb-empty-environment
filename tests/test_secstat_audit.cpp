// AUX_SEC_STAT field decoding and configuration overlap auditing.
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace arc::secure_shield;
using namespace arc_test_helpers;

TEST_CASE(aux_sec_stat_bit_layout_decodes_all_fields) {
    const std::uint32_t raw = reg::SEC_STAT_SSC | reg::SEC_STAT_NSRT |
                            reg::SEC_STAT_NSRU | reg::SEC_STAT_IRM |
                            reg::SEC_STAT_SUE | reg::SEC_STAT_NIC;
    SecureStat stat = SecureStat::fromRaw(raw);
    CHECK_EQ(stat.ssc, true);
    CHECK_EQ(stat.nsrt, true);
    CHECK_EQ(stat.nsru, true);
    CHECK_EQ(stat.irm, true);
    CHECK_EQ(stat.sue, true);
    CHECK_EQ(stat.nic, true);
    CHECK_EQ(stat.state(), SecurityState::Secure);
    CHECK_EQ(stat.toRaw(), raw);

    SecureStat normal = SecureStat::fromRaw(0);
    CHECK_EQ(normal.state(), SecurityState::Normal);
    CHECK_EQ(normal.toRaw(), 0u);

    // Only SSC set means secure state with all return/interrupt controls clear.
    SecureStat secure_only = SecureStat::fromRaw(reg::SEC_STAT_SSC);
    CHECK_EQ(secure_only.ssc, true);
    CHECK_EQ(secure_only.nsrt, false);
    CHECK_EQ(secure_only.irm, false);
}

TEST_CASE(register_image_carries_sec_stat_snapshot_into_config) {
    RegisterImage image;
    image.region_count = 0;
    image.mpu_en = mpuEn(true, PermissionBits::none());
    image.aux_sec_stat = reg::SEC_STAT_SSC | reg::SEC_STAT_IRM;
    ConfigReport report = parseRegisterImage(image);
    CHECK_EQ(report.config.sec_stat.ssc, true);
    CHECK_EQ(report.config.sec_stat.irm, true);
    CHECK_EQ(report.config.sec_stat.nsrt, false);
}

TEST_CASE(overlap_audit_flags_secure_overlaps) {
    std::vector<Region> regions = {
        // Low-priority-number large normal region shadows...
        makeRegion(0, 0x00000000u, 0x100000ull, true, false, PermissionBits::all()),
        // ...a naturally aligned secure 64 KiB region nested inside it
        // (base 0x10000 is 64 KiB aligned; dangerous isolation overlap).
        makeRegion(1, 0x00010000u, 0x10000ull, true, true,
                   PermissionBits::kernelAll()),
        // Disabled region must be ignored by the audit.
        makeRegion(2, 0x00002000u, 0x1000ull, false, true,
                   PermissionBits::kernelAll()),
    };
    MpuPolicy policy(buildConfiguration(regions, PermissionBits::none(), true));

    std::vector<MpuPolicy::OverlapFinding> findings = policy.auditOverlaps();
    CHECK_EQ(findings.size(), 1u);
    CHECK_EQ(findings[0].region_a, 0u);
    CHECK_EQ(findings[0].region_b, 1u);
    CHECK_EQ(findings[0].secure_involved, true);

    // The strict access gate still rejects normal-state access to the secure
    // nested region even though region 0 (lower number) would grant all perms.
    AccessRequest req{0x00010000, 1, AccessKind::Read, Privilege::User,
                      SecurityState::Normal};
    Decision decision = policy.checkAccess(req);
    CHECK_EQ(decision.allowed, false);
    CHECK_EQ(decision.reason, DenyReason::SecureRegionInNormalState);
    CHECK_EQ(decision.secure_regions.size(), 1u);
    CHECK_EQ(decision.secure_regions[0], 1u);
}

TEST_CASE(monitor_log_records_denials_and_allows) {
    SecureShieldMonitor monitor(crossDomainReport());
    monitor.registerGateway(Gateway{0x10000000u, 0x10000000u, "gw"});

    monitor.access(0x20000100u, 4, AccessKind::Write, Privilege::Kernel); // denied
    monitor.jump(0x10001000u, Privilege::User);                          // denied
    Decision call = monitor.callGateway(0x10000000u, Privilege::User);  // allowed
    CHECK_EQ(call.allowed, true);
    monitor.access(0x10000000u, 1, AccessKind::Read, Privilege::Kernel); // allowed

    const auto& log = monitor.eventLog();
    CHECK_EQ(log.size(), 4u);
    CHECK_EQ(log[0].allowed, false);
    CHECK_EQ(log[0].reason, DenyReason::SecureRegionInNormalState);
    CHECK_EQ(log[1].reason, DenyReason::SecureMidSegmentJump);
    CHECK_EQ(log[2].allowed, true);
    CHECK_EQ(log[3].allowed, true);

    monitor.clearLog();
    CHECK_EQ(monitor.eventLog().size(), 0u);
}

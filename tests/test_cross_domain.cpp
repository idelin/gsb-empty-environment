// Covers normal->secure gateway enforcement, mid-segment jumps, direct
// AUX_SEC_STAT rewrites and unaligned boundary-crossing attempts.
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace arc::secure_shield;
using namespace arc_test_helpers;

// Canonical SecureShield firmware layout used by the cross-domain tests is
// provided by arc_test_helpers::crossDomainReport() in test_helpers.hpp.

TEST_CASE(normal_jump_into_secure_midsegment_blocked_without_gateway) {
    MpuPolicy policy(crossDomainReport());

    // Arbitrary jump into the middle of the secure code segment.
    Decision mid = policy.checkControlTransfer(0x10001000u, Privilege::User,
                                              SecurityState::Normal);
    CHECK_EQ(mid.allowed, false);
    CHECK_EQ(mid.reason, DenyReason::SecureMidSegmentJump);
    CHECK_EQ(mid.winner_region, 1u);
    CHECK_EQ(mid.secure_regions.size(), 1u);
    CHECK_EQ(mid.secure_regions[0], 1u);

    // Even the segment base is blocked when no gateway is registered.
    Decision base = policy.checkControlTransfer(0x10000000u, Privilege::User,
                                              SecurityState::Normal);
    CHECK_EQ(base.allowed, false);
    CHECK_EQ(base.reason, DenyReason::SecureMidSegmentJump);

    // Odd (misaligned) jump target is rejected on alignment grounds first.
    Decision odd = policy.checkControlTransfer(0x10000001u, Privilege::User,
                                             SecurityState::Normal);
    CHECK_EQ(odd.allowed, false);
    CHECK_EQ(odd.reason, DenyReason::InstructionAlignment);

    // Ordinary jump inside normal user code is permitted by region 0 UE.
    Decision normal = policy.checkControlTransfer(0x00002000u, Privilege::User,
                                                 SecurityState::Normal);
    CHECK_EQ(normal.allowed, true);
    CHECK_EQ(normal.winner_region, 0u);

    // Jump into unmapped background without UE is denied by MPU_EN.
    Decision bg = policy.checkControlTransfer(0x30000000u, Privilege::User,
                                             SecurityState::Normal);
    CHECK_EQ(bg.allowed, false);
    CHECK_EQ(bg.reason, DenyReason::BackgroundPermissionDenied);
}

TEST_CASE(registered_gateway_authorizes_normal_to_secure_transition) {
    SecureShieldMonitor monitor(crossDomainReport());
    monitor.registerGateway(Gateway{0x10000000u, 0x10000000u, "secure_reset_entry"});

    CHECK_EQ(monitor.state(), SecurityState::Normal);
    CHECK_EQ(monitor.secStatRaw(), 0u);

    Decision call = monitor.callGateway(0x10000000u, Privilege::User);
    CHECK_EQ(call.allowed, true);
    CHECK_EQ(call.reason, DenyReason::None);
    CHECK_EQ(call.cross_domain_transition, true);
    CHECK_EQ(call.gateway_address, 0x10000000u);
    CHECK_EQ(call.gateway_secure_entry, 0x10000000u);

    // The monitor now models SSC=1.
    CHECK_EQ(monitor.state(), SecurityState::Secure);
    CHECK_EQ(monitor.secStatRaw() & reg::SEC_STAT_SSC, reg::SEC_STAT_SSC);

    // Secure-state execution inside the secure segment is allowed.
    Decision secure_exec = monitor.jump(0x10001000u, Privilege::Kernel);
    CHECK_EQ(secure_exec.allowed, true);
    CHECK_EQ(secure_exec.winner_region, 1u);

    // Secure-state read of secure code/data is allowed by KR.
    Decision secure_read = monitor.access(0x10000000u, 1, AccessKind::Read,
                                         Privilege::Kernel);
    CHECK_EQ(secure_read.allowed, true);
    Decision secure_data_read = monitor.access(0x20000100u, 4, AccessKind::Read,
                                              Privilege::Kernel);
    CHECK_EQ(secure_data_read.allowed, true);
}

TEST_CASE(trampoline_gateway_in_normal_memory_reaches_secure_entry) {
    SecureShieldMonitor monitor(crossDomainReport());
    // Gateway stub lives in normal executable memory; the SJLI-style switch
    // lands at the secure handler offset inside the S=1 code region.
    monitor.registerGateway(Gateway{0x00001000u, 0x10000100u, "sjli_trampoline"});

    Decision call = monitor.callGateway(0x00001000u, Privilege::User);
    CHECK_EQ(call.allowed, true);
    CHECK_EQ(call.cross_domain_transition, true);
    CHECK_EQ(call.gateway_secure_entry, 0x10000100u);
    CHECK_EQ(monitor.state(), SecurityState::Secure);

    Decision enter = monitor.jump(0x10000100u, Privilege::Kernel);
    CHECK_EQ(enter.allowed, true);
    CHECK_EQ(enter.winner_region, 1u);

    // A non-registered call target inside the trampoline page is just normal
    // code execution and must not switch security state.
    SecureShieldMonitor other(crossDomainReport());
    Decision plain = other.callGateway(0x00001004u, Privilege::User);
    CHECK_EQ(plain.allowed, true); // normal region UE permits the fetch
    CHECK_EQ(plain.cross_domain_transition, false);
    CHECK_EQ(other.state(), SecurityState::Normal);
}

TEST_CASE(normal_state_direct_sec_stat_write_denied) {
    SecureShieldMonitor monitor(crossDomainReport());

    // Even a kernel-privilege context is still in normal security state and
    // must not rewrite AUX_SEC_STAT to raise SSC by itself.
    Decision cheat = monitor.writeSecStat(reg::SEC_STAT_SSC, Privilege::Kernel);
    CHECK_EQ(cheat.allowed, false);
    CHECK_EQ(cheat.reason, DenyReason::SecureRegisterWriteDenied);
    CHECK_EQ(monitor.state(), SecurityState::Normal);
    CHECK_EQ(monitor.secStatRaw(), 0u);

    Decision cheat_all = monitor.writeSecStat(0x3Fu, Privilege::User);
    CHECK_EQ(cheat_all.allowed, false);
    CHECK_EQ(cheat_all.reason, DenyReason::SecureRegisterWriteDenied);
    CHECK_EQ(monitor.secStatRaw(), 0u);

    // Only the gateway path raises SSC; once secure, AUX_SEC_STAT writes are
    // accepted and the control bits decode faithfully.
    monitor.registerGateway(Gateway{0x10000000u, 0x10000000u, "entry"});
    Decision call = monitor.callGateway(0x10000000u, Privilege::User);
    CHECK_EQ(call.allowed, true);

    Decision cfg = monitor.writeSecStat(
        reg::SEC_STAT_SSC | reg::SEC_STAT_NSRT | reg::SEC_STAT_IRM,
        Privilege::Kernel);
    CHECK_EQ(cfg.allowed, true);
    CHECK_EQ(monitor.secStatRaw(),
             reg::SEC_STAT_SSC | reg::SEC_STAT_NSRT | reg::SEC_STAT_IRM);
    CHECK_EQ(monitor.secureStat().nsrt, true);
    CHECK_EQ(monitor.secureStat().irm, true);

    // NSRT traps a secure->normal return that clears SSC.
    Decision trapped = monitor.returnToNormal(Privilege::Kernel);
    CHECK_EQ(trapped.allowed, false);
    CHECK_EQ(trapped.reason, DenyReason::ReturnTrap);
    CHECK_EQ(monitor.state(), SecurityState::Secure);

    // Clearing SSC with NSRT deasserted completes the return to normal.
    Decision drop = monitor.writeSecStat(0u, Privilege::Kernel);
    CHECK_EQ(drop.allowed, true);
    CHECK_EQ(monitor.state(), SecurityState::Normal);

    // And the register write is blocked again from normal state.
    Decision again = monitor.writeSecStat(reg::SEC_STAT_SSC, Privilege::Kernel);
    CHECK_EQ(again.allowed, false);
    CHECK_EQ(again.reason, DenyReason::SecureRegisterWriteDenied);
}

TEST_CASE(unaligned_rw_crossing_secure_boundary_blocked) {
    MpuPolicy policy(crossDomainReport());

    // Unaligned 4-byte write at 0x20000FFE spans 0x20000FFE..0x20001002 and
    // crosses the secure data region end edge at 0x20001000 while SSC=0.
    AccessRequest crossing_word;
    crossing_word.address = 0x20000FFEu;
    crossing_word.width = 4;
    crossing_word.kind = AccessKind::Write;
    crossing_word.privilege = Privilege::Kernel;
    crossing_word.state = SecurityState::Normal;
    Decision word = policy.checkAccess(crossing_word);
    CHECK_EQ(word.allowed, false);
    CHECK_EQ(word.reason, DenyReason::UnalignedBoundaryCrossing);

    // Unaligned halfword at the very last byte of the secure page.
    AccessRequest crossing_half;
    crossing_half.address = 0x20000FFFu;
    crossing_half.width = 2;
    crossing_half.kind = AccessKind::Write;
    crossing_half.privilege = Privilege::Kernel;
    crossing_half.state = SecurityState::Normal;
    Decision half = policy.checkAccess(crossing_half);
    CHECK_EQ(half.allowed, false);
    CHECK_EQ(half.reason, DenyReason::UnalignedBoundaryCrossing);

    // An aligned word fully inside the secure data region is still blocked by
    // the normal-state secure gate.
    AccessRequest inside;
    inside.address = 0x20000100u;
    inside.width = 4;
    inside.kind = AccessKind::Write;
    inside.privilege = Privilege::Kernel;
    inside.state = SecurityState::Normal;
    Decision inside_decision = policy.checkAccess(inside);
    CHECK_EQ(inside_decision.allowed, false);
    CHECK_EQ(inside_decision.reason, DenyReason::SecureRegionInNormalState);

    // An aligned word ending exactly on the boundary does not cross, but the
    // secure gate still denies the bytes inside S region.
    AccessRequest edge_exact;
    edge_exact.address = 0x20000FFCu;
    edge_exact.width = 4;
    edge_exact.kind = AccessKind::Write;
    edge_exact.privilege = Privilege::Kernel;
    edge_exact.state = SecurityState::Normal;
    CHECK_EQ(policy.checkAccess(edge_exact).allowed, false);

    // The special normal-state boundary-crossing reason is state-specific:
    // under Secure state generic span adjudication applies. This crossing span
    // still overruns the secure page into background without kernel-write.
    crossing_word.state = SecurityState::Secure;
    Decision secure_cross = policy.checkAccess(crossing_word);
    CHECK_EQ(secure_cross.reason == DenyReason::UnalignedBoundaryCrossing, false);
    CHECK_EQ(secure_cross.allowed, false);

    // An unaligned access fully contained in a writable secure region is
    // allowed for the secure kernel context.
    AccessRequest secure_unaligned_inside;
    secure_unaligned_inside.address = 0x20000102u;
    secure_unaligned_inside.width = 4;
    secure_unaligned_inside.kind = AccessKind::Write;
    secure_unaligned_inside.privilege = Privilege::Kernel;
    secure_unaligned_inside.state = SecurityState::Secure;
    Decision secure_inside = policy.checkAccess(secure_unaligned_inside);
    CHECK_EQ(secure_inside.allowed, true);
    CHECK_EQ(secure_inside.winner_region, 2u);

    // A benign unaligned read entirely inside a permitted normal region is
    // not treated as a boundary attack.
    AccessRequest benign;
    benign.address = 0x00001002u; // not 4-byte aligned
    benign.width = 4;
    benign.kind = AccessKind::Read;
    benign.privilege = Privilege::User;
    benign.state = SecurityState::Normal;
    Decision benign_decision = policy.checkAccess(benign);
    CHECK_EQ(benign_decision.allowed, true);
    CHECK_EQ(benign_decision.winner_region, 0u);
}

TEST_CASE(one_call_verify_access_with_gateway_table) {
    RegisterImage image;
    image.region_count = 3;
    image.rdb[0] = rdb(0x00000000u, true);
    image.rdp[0] = rdp(0x100000ull,
                       PermissionBits{false, false, false, true, false, true}, false);
    image.rdb[1] = rdb(0x10000000u, true);
    image.rdp[1] = rdp(0x10000ull, PermissionBits{true, false, true, false, false, false},
                       true);
    image.rdb[2] = rdb(0x20000000u, true);
    image.rdp[2] = rdp(0x1000ull, PermissionBits{true, true, false, false, false, false},
                       true);
    image.mpu_en = mpuEn(true, PermissionBits{false, false, false, true, false, false});
    image.aux_sec_stat = 0;

    AccessRequest data_req{0x20000100u, 4, AccessKind::Write, Privilege::Kernel,
                      SecurityState::Normal};
    Decision denied = verifyAccess(image, data_req);
    CHECK_EQ(denied.allowed, false);
    CHECK_EQ(denied.reason, DenyReason::SecureRegionInNormalState);

    std::vector<Gateway> gateways = {Gateway{0x10000000u, 0x10000000u, "gw"}};

    Decision illegal = verifyControlTransfer(image, 0x10001000u, Privilege::User,
                                             SecurityState::Normal, gateways);
    CHECK_EQ(illegal.allowed, false);
    CHECK_EQ(illegal.reason, DenyReason::SecureMidSegmentJump);

    Decision gateway_call = verifyControlTransfer(
        image, 0x10000000u, Privilege::User, SecurityState::Normal, gateways);
    CHECK_EQ(gateway_call.allowed, true);
    CHECK_EQ(gateway_call.cross_domain_transition, true);
    CHECK_EQ(gateway_call.gateway_secure_entry, 0x10000000u);

    Decision no_gateway = verifyControlTransfer(image, 0x10000000u, Privilege::User,
                                             SecurityState::Normal, {});
    CHECK_EQ(no_gateway.allowed, false);
    CHECK_EQ(no_gateway.reason, DenyReason::SecureMidSegmentJump);
}

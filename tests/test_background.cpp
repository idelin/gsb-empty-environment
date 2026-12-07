// Covers MPU_EN background permission boundaries and region-vs-background
// fallback semantics.
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace arc::secure_shield;
using namespace arc_test_helpers;

TEST_CASE(background_permissions_enforce_six_bit_boundaries) {
    // Background grants kernel RWX only; no user bits.
    ConfigReport report = buildConfiguration(
        {}, PermissionBits::kernelAll(), /*mpu_enabled=*/true, SecureStat{});
    CHECK_EQ(report.config.region_count, 0u);
    MpuPolicy policy(std::move(report));

    auto req = [](AccessKind kind, Privilege priv, std::uint64_t addr = 0x40000000ull) {
        return AccessRequest{addr, 1, kind, priv, SecurityState::Normal};
    };

    CHECK_EQ(policy.checkAccess(req(AccessKind::Read, Privilege::Kernel)).allowed, true);
    CHECK_EQ(policy.checkAccess(req(AccessKind::Write, Privilege::Kernel)).allowed, true);
    CHECK_EQ(policy.checkAccess(req(AccessKind::Execute, Privilege::Kernel)).allowed, true);

    Decision user_read = policy.checkAccess(req(AccessKind::Read, Privilege::User));
    CHECK_EQ(user_read.allowed, false);
    CHECK_EQ(user_read.reason, DenyReason::BackgroundPermissionDenied);
    CHECK_EQ(user_read.winner_region, NO_REGION);

    CHECK_EQ(policy.checkAccess(req(AccessKind::Write, Privilege::User)).reason,
             DenyReason::BackgroundPermissionDenied);
    CHECK_EQ(policy.checkAccess(req(AccessKind::Execute, Privilege::User)).reason,
             DenyReason::BackgroundPermissionDenied);
}

TEST_CASE(background_user_read_only_blocks_write_and_execute) {
    PermissionBits bg{false, false, false, true, false, false}; // UR only
    MpuPolicy policy(buildConfiguration({}, bg, true));

    AccessRequest read{0xF0000000u, 1, AccessKind::Read, Privilege::User,
                       SecurityState::Normal};
    CHECK_EQ(policy.checkAccess(read).allowed, true);

    AccessRequest write = read;
    write.kind = AccessKind::Write;
    Decision wd = policy.checkAccess(write);
    CHECK_EQ(wd.allowed, false);
    CHECK_EQ(wd.reason, DenyReason::BackgroundPermissionDenied);

    AccessRequest exec = read;
    exec.kind = AccessKind::Execute;
    Decision ed = policy.checkAccess(exec);
    CHECK_EQ(ed.allowed, false);
    CHECK_EQ(ed.reason, DenyReason::BackgroundPermissionDenied);

    // Kernel has no background bits in this configuration either.
    AccessRequest kread = read;
    kread.privilege = Privilege::Kernel;
    CHECK_EQ(policy.checkAccess(kread).reason, DenyReason::BackgroundPermissionDenied);
}

TEST_CASE(region_hit_takes_precedence_over_background_at_boundary) {
    // One 4 KiB region [0x1000, 0x2000) with user read-only.
    std::vector<Region> regions = {
        makeRegion(0, 0x00001000u, 0x1000ull, true, false,
                   PermissionBits{false, false, false, true, false, false}), // UR
    };
    // Background is fully permissive; the region must still govern hits.
    MpuPolicy policy(buildConfiguration(regions, PermissionBits::all(), true));

    AccessRequest inside{0x1100, 1, AccessKind::Write, Privilege::User,
                         SecurityState::Normal};
    Decision inside_write = policy.checkAccess(inside);
    CHECK_EQ(inside_write.allowed, false);
    CHECK_EQ(inside_write.reason, DenyReason::PermissionDenied);
    CHECK_EQ(inside_write.winner_region, 0u);

    AccessRequest inside_read = inside;
    inside_read.kind = AccessKind::Read;
    CHECK_EQ(policy.checkAccess(inside_read).allowed, true);
    CHECK_EQ(policy.checkAccess(inside_read).winner_region, 0u);

    // Address at the exclusive end falls back to the (permissive) background.
    AccessRequest at_end = inside_read;
    at_end.address = 0x2000;
    Decision at_end_decision = policy.checkAccess(at_end);
    CHECK_EQ(at_end_decision.allowed, true);
    CHECK_EQ(at_end_decision.winner_region, NO_REGION);

    // Address one below the base is background as well.
    at_end.address = 0x0FFF;
    CHECK_EQ(policy.checkAccess(at_end).winner_region, NO_REGION);
    CHECK_EQ(policy.checkAccess(at_end).allowed, true);
}

TEST_CASE(mpu_en_raw_codec_matches_background_fields) {
    PermissionBits perms{true, false, true, false, true, true}; // KR, KE, UW, UE
    std::uint32_t word = mpuEn(true, perms);
    CHECK_EQ(word & reg::MPU_EN_ENABLE, reg::MPU_EN_ENABLE);
    CHECK_EQ(word & reg::MPU_EN_KR, reg::MPU_EN_KR);
    CHECK_EQ(word & reg::MPU_EN_KE, reg::MPU_EN_KE);
    CHECK_EQ(word & reg::MPU_EN_UW, reg::MPU_EN_UW);
    CHECK_EQ(word & reg::MPU_EN_UE, reg::MPU_EN_UE);
    CHECK_EQ(word & reg::MPU_EN_KW, 0u);
    CHECK_EQ(word & reg::MPU_EN_UR, 0u);

    RegisterImage image;
    image.region_count = 0;
    image.mpu_en = word;
    ConfigReport report = parseRegisterImage(image);
    CHECK_EQ(report.config.mpu_enabled, true);
    CHECK_EQ(report.config.background, perms);

    // MPU_EN.EN=0 models the MPU being disabled: accesses are allowed through
    // the policy engine with an explicit disabled detail.
    RegisterImage disabled = image;
    disabled.mpu_en = perms.toMpuEnBits(); // EN bit clear
    MpuPolicy off(parseRegisterImage(disabled));
    AccessRequest req{0x80000000u, 1, AccessKind::Write, Privilege::User,
                      SecurityState::Normal};
    Decision decision = off.checkAccess(req);
    CHECK_EQ(decision.allowed, true);
}

TEST_CASE(background_used_for_all_unmapped_peripheral_space) {
    // Shared peripheral window defaults to normal user read/write (typical
    // SecureShield integration where peripherals are shared).
    PermissionBits bg{false, false, false, true, true, false}; // UR+UW
    SecureShieldMonitor monitor(buildConfiguration({}, bg, true));

    Decision uart = monitor.access(0xF0000000u, 4, AccessKind::Read,
                                  Privilege::User);
    CHECK_EQ(uart.allowed, true);
    Decision uart_write = monitor.access(0xF0000004u, 4, AccessKind::Write,
                                         Privilege::User);
    CHECK_EQ(uart_write.allowed, true);
    // Peripheral execute is never granted by background.
    Decision uart_exec = monitor.jump(0xF0000000u, Privilege::User);
    CHECK_EQ(uart_exec.allowed, false);
    CHECK_EQ(uart_exec.reason, DenyReason::BackgroundPermissionDenied);

    // Every monitor event is logged for host-side trace review.
    CHECK_EQ(monitor.eventLog().size(), 3u);
}

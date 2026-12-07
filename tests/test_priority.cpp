// Covers ARC v2 minimum-region-number priority arbitration.
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace arc::secure_shield;
using namespace arc_test_helpers;

TEST_CASE(priority_lower_index_wins_over_higher_index) {
    // Region 0 covers the low 1 MiB and grants kernel RWX only.
    // Region 1 covers the low 64 KiB and grants user RWX.
    // Address 0x1000 is covered by both; region number 0 must win.
    std::vector<Region> regions = {
        makeRegion(0, 0x00000000u, 0x100000ull, true, false,
                   PermissionBits::kernelAll()),
        makeRegion(1, 0x00000000u, 0x10000ull, true, false,
                   PermissionBits::userAll()),
    };
    ConfigReport report = buildConfiguration(
        regions, PermissionBits::none(), /*mpu_enabled=*/true, SecureStat{});
    CHECK_MSG(report.ok(), report.issues.empty() ? "config ok"
                                                   : report.issues.front().message);

    MpuPolicy policy(std::move(report));

    AccessRequest user_read;
    user_read.address = 0x1000;
    user_read.kind = AccessKind::Read;
    user_read.privilege = Privilege::User;
    user_read.state = SecurityState::Normal;

    Decision denied = policy.checkAccess(user_read);
    CHECK_EQ(denied.allowed, false);
    CHECK_EQ(denied.reason, DenyReason::PermissionDenied);
    CHECK_EQ(denied.winner_region, 0u);
    CHECK_EQ(denied.covering_regions.size(), 2u);
    CHECK_EQ(denied.covering_regions[0], 0u);
    CHECK_EQ(denied.covering_regions[1], 1u);

    AccessRequest kernel_read = user_read;
    kernel_read.privilege = Privilege::Kernel;
    Decision allowed = policy.checkAccess(kernel_read);
    CHECK_EQ(allowed.allowed, true);
    CHECK_EQ(allowed.reason, DenyReason::None);
    CHECK_EQ(allowed.winner_region, 0u);

    // User execute is also decided by region 0 (no UE), not by region 1.
    AccessRequest user_exec = user_read;
    user_exec.kind = AccessKind::Execute;
    Decision exec_denied = policy.checkAccess(user_exec);
    CHECK_EQ(exec_denied.allowed, false);
    CHECK_EQ(exec_denied.reason, DenyReason::PermissionDenied);
    CHECK_EQ(exec_denied.winner_region, 0u);
}

TEST_CASE(priority_lower_index_allows_even_if_higher_denies) {
    // Region 0 grants user read; region 1 (higher number, overlapping) grants
    // nothing. The minimum-number winner's permission is what counts.
    std::vector<Region> regions = {
        makeRegion(0, 0x00000000u, 0x10000ull, true, false,
                   PermissionBits{false, false, false, true, false, false}), // UR only
        makeRegion(1, 0x00000000u, 0x10000ull, true, false,
                   PermissionBits::none()),
    };
    MpuPolicy policy(buildConfiguration(regions, PermissionBits::none(), true));

    AccessRequest req;
    req.address = 0x2000;
    req.kind = AccessKind::Read;
    req.privilege = Privilege::User;
    req.state = SecurityState::Normal;

    Decision decision = policy.checkAccess(req);
    CHECK_EQ(decision.allowed, true);
    CHECK_EQ(decision.winner_region, 0u);

    // Write is not granted by winner region 0.
    req.kind = AccessKind::Write;
    Decision write = policy.checkAccess(req);
    CHECK_EQ(write.allowed, false);
    CHECK_EQ(write.reason, DenyReason::PermissionDenied);
    CHECK_EQ(write.winner_region, 0u);
}

TEST_CASE(priority_region_fifteen_and_boundary_fallback) {
    // Only region 15 is enabled at 0x60000000 (1 MiB, kernel RWX).
    std::array<Region, MAX_REGIONS> slots{};
    for (std::size_t i = 0; i < MAX_REGIONS; ++i) {
        slots[i] = makeRegion(static_cast<std::uint32_t>(i), 0, 32, false, false,
                              PermissionBits::none());
    }
    slots[15] = makeRegion(15, 0x60000000u, 0x100000ull, true, false,
                           PermissionBits::kernelAll());

    ConfigReport report;
    report.config.regions = slots;
    report.config.region_count = MAX_REGIONS;
    report.config.background = PermissionBits::none();
    report.config.mpu_enabled = true;
    MpuPolicy policy(std::move(report));

    AccessRequest req;
    req.kind = AccessKind::Read;
    req.privilege = Privilege::Kernel;
    req.state = SecurityState::Normal;

    req.address = 0x60001234;
    Decision hit = policy.checkAccess(req);
    CHECK_EQ(hit.allowed, true);
    CHECK_EQ(hit.winner_region, 15u);
    CHECK_EQ(hit.covering_regions.size(), 1u);

    // Exactly one byte past the 1 MiB region end falls through to background.
    req.address = 0x60100000;
    Decision bg = policy.checkAccess(req);
    CHECK_EQ(bg.allowed, false);
    CHECK_EQ(bg.reason, DenyReason::BackgroundPermissionDenied);
    CHECK_EQ(bg.winner_region, NO_REGION);
}

TEST_CASE(priority_from_raw_register_snapshot) {
    // Same overlap scenario encoded as raw MPU_RDB/MPU_RDP words.
    RegisterImage image;
    image.region_count = 2;
    image.rdb[0] = rdb(0x00000000u, true);
    image.rdp[0] = rdp(0x100000ull, PermissionBits::kernelAll(), false);
    image.rdb[1] = rdb(0x00000000u, true);
    image.rdp[1] = rdp(0x10000ull, PermissionBits::userAll(), false);
    image.mpu_en = mpuEn(true, PermissionBits::none());
    image.aux_sec_stat = 0;

    ConfigReport report = parseRegisterImage(image);
    CHECK_MSG(report.ok(), report.issues.empty() ? "raw config valid"
                                                   : report.issues.front().message);
    MpuPolicy policy(std::move(report));

    AccessRequest user_read{0x1000, 1, AccessKind::Read, Privilege::User,
                           SecurityState::Normal};
    Decision decision = policy.checkAccess(user_read);
    CHECK_EQ(decision.allowed, false);
    CHECK_EQ(decision.winner_region, 0u);
    CHECK_EQ(decision.reason, DenyReason::PermissionDenied);
}

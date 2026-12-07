// Covers base 32-byte/natural alignment rejection and size-code legality.
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace arc::secure_shield;
using namespace arc_test_helpers;

TEST_CASE(size_code_encoding_round_trip_and_bounds) {
    CHECK_EQ(encodeSizeCode(32ull).value_or(999u), 0u);   // 2^5  -> code 0
    CHECK_EQ(encodeSizeCode(64ull).value_or(999u), 1u);   // 2^6  -> code 1
    CHECK_EQ(encodeSizeCode(0x1000ull).value_or(999u), 7u); // 2^12 -> code 7
    CHECK_EQ(encodeSizeCode(0x100000000ull).value_or(999u), 27u); // 2^32 -> code 27

    CHECK_EQ(decodeSizeCode(0).value_or(0), 32ull);
    CHECK_EQ(decodeSizeCode(7).value_or(0), 0x1000ull);
    CHECK_EQ(decodeSizeCode(27).value_or(0), 0x100000000ull);
    CHECK_EQ(decodeSizeCode(28).has_value(), false);
    CHECK_EQ(decodeSizeCode(31).has_value(), false);

    CHECK_EQ(encodeSizeCode(31ull).has_value(), false);    // below 32 B
    CHECK_EQ(encodeSizeCode(100ull).has_value(), false);   // not power of two
    CHECK_EQ(encodeSizeCode(0x100000001ull).has_value(), false); // above 4 GiB
}

TEST_CASE(unaligned_base_not_32_byte_rejected_structured) {
    Region bad = makeRegion(3, 0x00001004u, 0x1000ull, true, false,
                            PermissionBits::all());
    CHECK_EQ(validateRegion(bad), ConfigError::BaseNot32ByteAligned);

    ConfigReport report = buildConfiguration({bad}, PermissionBits::none(), true);
    CHECK_EQ(report.ok(), false);
    CHECK_EQ(report.issues.size(), 1u);
    // buildConfiguration assigns region numbers from vector slot positions.
    CHECK_EQ(report.issues[0].region, 0);
    CHECK_EQ(report.issues[0].code, ConfigError::BaseNot32ByteAligned);

    // Fail-closed: an enabled invalid region blocks adjudication.
    MpuPolicy policy(std::move(report));
    AccessRequest req{0x1004, 1, AccessKind::Read, Privilege::Kernel,
                      SecurityState::Normal};
    Decision decision = policy.checkAccess(req);
    CHECK_EQ(decision.allowed, false);
    CHECK_EQ(decision.reason, DenyReason::InvalidConfiguration);
}

TEST_CASE(unaligned_base_not_32_byte_rejected_raw_rdb) {
    RegisterImage image;
    image.region_count = 1;
    // RDB word with attempted base 0x1008 (bit 3 set) and E=1.
    image.rdb[0] = 0x00001008u | reg::RDB_ENABLE;
    image.rdp[0] = rdp(0x1000ull, PermissionBits::all());
    image.mpu_en = mpuEn(true, PermissionBits::none());

    ConfigReport report = parseRegisterImage(image);
    CHECK_EQ(report.ok(), false);
    bool found_alignment = false;
    for (const ConfigIssue& issue : report.issues) {
        if (issue.code == ConfigError::BaseNot32ByteAligned) found_alignment = true;
    }
    CHECK_MSG(found_alignment, "expected BaseNot32ByteAligned issue");

    MpuPolicy policy(std::move(report));
    AccessRequest req{0x1008, 1, AccessKind::Read, Privilege::Kernel,
                      SecurityState::Normal};
    CHECK_EQ(policy.checkAccess(req).reason, DenyReason::InvalidConfiguration);
}

TEST_CASE(base_32_aligned_but_not_naturally_aligned_rejected) {
    // 0x1020 is 32-byte aligned (0x1020 % 32 == 0) but a 4 KiB region requires
    // 4 KiB natural alignment: 0x1020 % 0x1000 == 0x20.
    Region bad = makeRegion(0, 0x00001020u, 0x1000ull, true, false,
                            PermissionBits::all());
    CHECK_EQ(validateRegion(bad), ConfigError::BaseNotNaturallyAligned);

    RegisterImage image;
    image.region_count = 1;
    image.rdb[0] = rdb(0x1020u, true);
    image.rdp[0] = rdp(0x1000ull, PermissionBits::all());
    image.mpu_en = mpuEn(true, PermissionBits::none());
    ConfigReport report = parseRegisterImage(image);
    bool found_natural = false;
    for (const ConfigIssue& issue : report.issues) {
        if (issue.code == ConfigError::BaseNotNaturallyAligned) found_natural = true;
    }
    CHECK_MSG(found_natural, "expected BaseNotNaturallyAligned issue");
}

TEST_CASE(legal_minimum_and_maximum_regions_accepted) {
    // Minimum 32 B region at a 32 B aligned base.
    Region tiny = makeRegion(0, 0x00001000u, 32ull, true, false,
                             PermissionBits::all());
    CHECK_EQ(validateRegion(tiny), ConfigError::None);

    // A 32 B region may start at any 32 B boundary, e.g. 0x1020.
    Region tiny2 = makeRegion(1, 0x00001020u, 32ull, true, false,
                              PermissionBits::all());
    CHECK_EQ(validateRegion(tiny2), ConfigError::None);

    // Maximum 4 GiB region covers the whole address space at base 0.
    Region huge = makeRegion(2, 0x00000000u, 0x100000000ull, true, false,
                             PermissionBits::all());
    CHECK_EQ(validateRegion(huge), ConfigError::None);

    ConfigReport report = buildConfiguration({tiny, tiny2, huge},
                                            PermissionBits::none(), true);
    CHECK_MSG(report.ok(), report.issues.empty() ? "all legal"
                                                  : report.issues.front().message);
}

TEST_CASE(illegal_size_encodings_rejected) {
    // Reserved RDP size code 28 (would decode to 8 GiB).
    RegisterImage image;
    image.region_count = 1;
    image.rdb[0] = rdb(0x00000000u, true);
    image.rdp[0] = 28u | PermissionBits::all().toRdpBits();
    image.mpu_en = mpuEn(true, PermissionBits::none());
    ConfigReport report = parseRegisterImage(image);
    bool found_code = false;
    for (const ConfigIssue& issue : report.issues) {
        if (issue.code == ConfigError::SizeCodeReserved) found_code = true;
    }
    CHECK_MSG(found_code, "expected SizeCodeReserved for code 28");

    // Structured non-power-of-two and out-of-range sizes.
    CHECK_EQ(validateRegion(makeRegion(0, 0x1000, 100ull, true, false,
                                       PermissionBits::all())),
              ConfigError::SizeNotPowerOfTwo);
    CHECK_EQ(validateRegion(makeRegion(0, 0x1000, 16ull, true, false,
                                       PermissionBits::all())),
              ConfigError::SizeBelowMinimum);
    CHECK_EQ(validateRegion(makeRegion(0, 0, 0x200000000ull, true, false,
                                       PermissionBits::all())),
              ConfigError::SizeAboveMaximum);
    // Region whose range overruns the 32-bit space.
    CHECK_EQ(validateRegion(makeRegion(0, 0x80000000u, 0x100000000ull, true, false,
                                       PermissionBits::all())),
              ConfigError::AddressRangeOverflow);
}

TEST_CASE(more_than_sixteen_regions_rejected) {
    std::vector<Region> too_many(17);
    for (std::size_t i = 0; i < too_many.size(); ++i) {
        too_many[i] = makeRegion(static_cast<std::uint32_t>(i),
                                 static_cast<std::uint32_t>(i * 0x1000u),
                                 0x1000ull, false, false, PermissionBits::none());
    }
    ConfigReport report = buildConfiguration(too_many, PermissionBits::none(), true);
    bool count_issue = false;
    for (const ConfigIssue& issue : report.issues) {
        if (issue.code == ConfigError::RegionCountOutOfRange) count_issue = true;
    }
    CHECK_MSG(count_issue, "expected RegionCountOutOfRange");
}

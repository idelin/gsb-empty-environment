#include <cstdint>

#include "opal_test.hpp"
#include "tcg_opal/tcg_opal.hpp"

using namespace tcg::opal;

OPAL_TEST(lba_range_geometry_and_overlap) {
    const LbaRange a{0, 10};
    const LbaRange b{10, 20};
    OPAL_CHECK(a.valid());
    OPAL_CHECK_EQ(a.end(), 10u);
    OPAL_CHECK(a.contains(0));
    OPAL_CHECK(a.contains(9));
    OPAL_CHECK(!a.contains(10));
    // Half-open adjacent intervals do not overlap: boundaries are exclusive.
    OPAL_CHECK(!a.overlaps(b));
    OPAL_CHECK(b.overlaps(LbaRange{5, 10}));   // [5,15) vs [10,20) share 10..14
    OPAL_CHECK(a.overlaps(LbaRange{5, 10}));   // [0,10) vs [5,15) share 5..9
    OPAL_CHECK(a.containsRange(LbaRange{2, 4}));
    OPAL_CHECK(!a.containsRange(LbaRange{8, 4}));

    const LbaRange overflow{UINT64_MAX, 1};
    OPAL_CHECK(!overflow.valid());
    const LbaRange zeroLength{0, 0};
    OPAL_CHECK(!zeroLength.valid());
}

OPAL_TEST(range_table_enforces_disjoint_boundaries) {
    RangeTable table(1000, 8);
    OPAL_CHECK_OK(table.initializeGlobal());
    OPAL_CHECK(table.globalInitialized());

    LockingRange r1;
    r1.id = 1;
    r1.lba = LbaRange{100, 100};
    OPAL_CHECK_OK(table.configure(r1));

    LockingRange r2;
    r2.id = 2;
    r2.lba = LbaRange{300, 200};
    OPAL_CHECK_OK(table.configure(r2));

    // Overlapping sub-range is rejected and reports the conflicting id.
    LockingRange overlap;
    overlap.id = 3;
    overlap.lba = LbaRange{150, 50};
    Status overlapStatus = table.configure(overlap);
    OPAL_CHECK_EQ(overlapStatus.code(), OpalError::RangeOverlap);
    OPAL_CHECK(!table.find(3));
    const std::vector<std::uint32_t> conflicts =
        table.overlappingIds(LbaRange{150, 50});
    OPAL_CHECK_EQ(conflicts.size(), 1u);
    OPAL_CHECK_EQ(conflicts[0], 1u);

    // Extent escaping the device capacity is invalid.
    LockingRange outOfBounds;
    outOfBounds.id = 4;
    outOfBounds.lba = LbaRange{900, 200};
    OPAL_CHECK_EQ(table.configure(outOfBounds).code(), OpalError::InvalidLbaRange);

    // Zero-length range rejected.
    LockingRange empty;
    empty.id = 5;
    empty.lba = LbaRange{0, 0};
    OPAL_CHECK_EQ(table.configure(empty).code(), OpalError::InvalidLbaRange);

    // Replacing range 1 with a disjoint extent is allowed (self excluded).
    r1.lba = LbaRange{100, 50};
    OPAL_CHECK_OK(table.configure(r1));

    // New extent of range 1 now overlaps range 2.
    r1.lba = LbaRange{250, 100};
    OPAL_CHECK_EQ(table.configure(r1).code(), OpalError::RangeOverlap);

    // Global extent is fixed to the device capacity.
    LockingRange globalBad;
    globalBad.id = 0;
    globalBad.lba = LbaRange{0, 999};
    OPAL_CHECK_EQ(table.configure(globalBad).code(),
                  OpalError::GlobalRangeImmutableExtent);
    LockingRange globalOk;
    globalOk.id = 0;
    globalOk.lba = LbaRange{0, 1000};
    globalOk.readLocked = false;
    globalOk.writeLocked = true;
    OPAL_CHECK_OK(table.configure(globalOk));

    OPAL_CHECK_OK(table.validateBoundaries());
    OPAL_CHECK_EQ(table.all().size(), 3u); // global + r1 + r2
}

OPAL_TEST(range_table_limit_and_removal) {
    RangeTable table(10000, 2);
    OPAL_CHECK_OK(table.initializeGlobal());
    for (std::uint32_t id = 1; id <= 2; ++id) {
        LockingRange range;
        range.id = id;
        range.lba = LbaRange{static_cast<std::uint64_t>(id) * 1000, 100};
        OPAL_CHECK_OK(table.configure(range));
    }
    LockingRange third;
    third.id = 3;
    third.lba = LbaRange{5000, 100};
    OPAL_CHECK_EQ(table.configure(third).code(), OpalError::RangeLimitExceeded);

    OPAL_CHECK_EQ(table.remove(0).code(), OpalError::AuthorityDenied);
    OPAL_CHECK_OK(table.remove(1));
    OPAL_CHECK_EQ(table.remove(1).code(), OpalError::RangeNotFound);
    OPAL_CHECK_OK(table.validateBoundaries());
}

OPAL_TEST(range_resolution_and_access_decisions) {
    RangeTable table(1000, 8);
    OPAL_CHECK_OK(table.initializeGlobal(true, true)); // factory fully locked
    LockingRange r1;
    r1.id = 1;
    r1.lba = LbaRange{100, 100};
    r1.readLocked = true;
    r1.writeLocked = true;
    OPAL_CHECK_OK(table.configure(r1));
    LockingRange r2;
    r2.id = 2;
    r2.lba = LbaRange{300, 200};
    r2.readLocked = false;
    r2.writeLocked = true;
    OPAL_CHECK_OK(table.configure(r2));

    // Most-specific sub-range wins over the global extent.
    OPAL_CHECK_EQ(table.resolve(150).id, 1u);
    OPAL_CHECK_EQ(table.resolve(350).id, 2u);
    OPAL_CHECK_EQ(table.resolve(600).id, 0u);
    OPAL_CHECK_EQ(table.resolve(999).id, 0u);

    // Global locked: data access denied.
    AccessDecision globalRead = table.evaluate(600, AccessMode::Read);
    OPAL_CHECK_FALSE(globalRead.allowed);
    OPAL_CHECK_EQ(globalRead.rangeId, 0u);
    OPAL_CHECK_EQ(globalRead.reason, OpalError::RangeLocked);

    // Range 1 fully locked.
    OPAL_CHECK_FALSE(table.evaluate(150, AccessMode::Read).allowed);
    OPAL_CHECK_FALSE(table.evaluate(150, AccessMode::Write).allowed);
    OPAL_CHECK_FALSE(table.evaluate(150, AccessMode::ReadWrite).allowed);

    // Range 2 read-unlocked but write-locked.
    OPAL_CHECK_TRUE(table.evaluate(350, AccessMode::Read).allowed);
    AccessDecision write = table.evaluate(350, AccessMode::Write);
    OPAL_CHECK_FALSE(write.allowed);
    OPAL_CHECK_EQ(write.rangeId, 2u);

    // Unlock global read+write -> outside sub-ranges becomes accessible.
    OPAL_CHECK_OK(table.setLockState(0, false, false));
    OPAL_CHECK_TRUE(table.evaluate(600, AccessMode::ReadWrite).allowed);

    // Unlock range 1 read only.
    OPAL_CHECK_OK(table.setLockState(1, false, true));
    OPAL_CHECK_TRUE(table.evaluate(150, AccessMode::Read).allowed);
    OPAL_CHECK_FALSE(table.evaluate(150, AccessMode::Write).allowed);

    // Removing range 1 makes its LBAs fall back to the global policy.
    OPAL_CHECK_OK(table.remove(1));
    OPAL_CHECK_EQ(table.resolve(150).id, 0u);
    OPAL_CHECK_TRUE(table.evaluate(150, AccessMode::ReadWrite).allowed);
}

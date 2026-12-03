#include "mini_test.hpp"

#include "rdma_guard/psn_window.hpp"

using namespace rdma_guard;

TEST_CASE("in-order PSN sequence is accepted and duplicates rejected") {
    PsnWindow window(16);
    window.reset(100);
    for (uint32_t psn = 100; psn < 116; ++psn) {
        CHECK_EQ(static_cast<int>(window.check(psn)),
                 static_cast<int>(PsnStatus::New));
    }
    CHECK_EQ(window.basePsn(), 116u);

    // Every accepted PSN is now behind the compacted base -> stale replay.
    CHECK_EQ(static_cast<int>(window.check(100)),
             static_cast<int>(PsnStatus::StaleReplay));
    CHECK_EQ(static_cast<int>(window.check(115)),
             static_cast<int>(PsnStatus::StaleReplay));

    // The next fresh PSN after the window is accepted.
    CHECK_EQ(static_cast<int>(window.check(116)),
             static_cast<int>(PsnStatus::New));
}

TEST_CASE("duplicate inside the window is detected before compaction") {
    PsnWindow window(32);
    window.reset(0);
    CHECK_EQ(static_cast<int>(window.check(5)), static_cast<int>(PsnStatus::New));
    CHECK_EQ(static_cast<int>(window.check(5)),
             static_cast<int>(PsnStatus::Duplicate));
    CHECK_EQ(static_cast<int>(window.inspect(5)),
             static_cast<int>(PsnStatus::Duplicate));
    // inspect is non-mutating: a fresh offset still reports New.
    CHECK_EQ(static_cast<int>(window.inspect(6)),
             static_cast<int>(PsnStatus::New));
}

TEST_CASE("out-of-order PSNs fill the bitmap and compact contiguously") {
    PsnWindow window(8);
    window.reset(0);

    CHECK_EQ(static_cast<int>(window.check(5)), static_cast<int>(PsnStatus::New));
    CHECK_EQ(static_cast<int>(window.check(0)), static_cast<int>(PsnStatus::New));
    CHECK_EQ(window.basePsn(), 1u);  // only PSN 0 was contiguous

    CHECK_EQ(static_cast<int>(window.check(1)), static_cast<int>(PsnStatus::New));
    CHECK_EQ(window.basePsn(), 2u);

    // PSN 5 arrived early and is still resident in the bitmap at offset 3.
    CHECK_EQ(static_cast<int>(window.check(5)),
             static_cast<int>(PsnStatus::Duplicate));

    for (uint32_t psn = 2; psn <= 4; ++psn) {
        CHECK_EQ(static_cast<int>(window.check(psn)),
                 static_cast<int>(PsnStatus::New));
    }
    // Filling the gap lets compaction retire the whole contiguous run,
    // including the early PSN 5; the base has moved past it.
    CHECK_TRUE(window.basePsn() >= 6u);
}

TEST_CASE("24-bit PSN wrap-around is handled correctly") {
    PsnWindow window(16);
    window.reset(kPsnModulus - 2);  // 0xFFFFFE

    CHECK_EQ(static_cast<int>(window.check(0xFFFFFE)),
             static_cast<int>(PsnStatus::New));
    CHECK_EQ(static_cast<int>(window.check(0xFFFFFF)),
             static_cast<int>(PsnStatus::New));
    CHECK_EQ(static_cast<int>(window.check(0x000000)),
             static_cast<int>(PsnStatus::New));
    CHECK_EQ(window.basePsn(), 1u);

    // Wrapped PSNs are now old.
    CHECK_EQ(static_cast<int>(window.check(0xFFFFFF)),
             static_cast<int>(PsnStatus::StaleReplay));
    CHECK_EQ(static_cast<int>(window.check(0x000000)),
             static_cast<int>(PsnStatus::StaleReplay));

    // Continue across the boundary.
    CHECK_EQ(static_cast<int>(window.check(1)), static_cast<int>(PsnStatus::New));
    CHECK_EQ(window.basePsn(), 2u);
}

TEST_CASE("PSN far outside the window is rejected as injection") {
    PsnWindow window(8);
    window.reset(0);
    CHECK_EQ(static_cast<int>(window.check(100)),
             static_cast<int>(PsnStatus::TooFarAhead));
    CHECK_EQ(window.basePsn(), 0u);  // rejected packet did not move the base

    // A PSN just beyond the forward edge is also out of window.
    CHECK_EQ(static_cast<int>(window.inspect(8)),
             static_cast<int>(PsnStatus::TooFarAhead));
    // The last in-window slot is valid.
    CHECK_EQ(static_cast<int>(window.inspect(7)),
             static_cast<int>(PsnStatus::New));
}

TEST_CASE("window size is clamped to the supported range") {
    PsnWindow tiny(1);
    CHECK_EQ(tiny.windowSlots(), kMinPsnWindowSlots);
    PsnWindow huge(0xFFFFFFFFu);
    CHECK_EQ(huge.windowSlots(), kMaxPsnWindowSlots);
    PsnWindow normal(256);
    CHECK_EQ(normal.windowSlots(), 256u);
}

TEST_CASE("reset clears all seen state and restores the base") {
    PsnWindow window(16);
    window.check(0);
    window.check(1);
    CHECK_EQ(window.basePsn(), 2u);
    window.reset(0x123456);
    CHECK_EQ(window.basePsn(), 0x123456u);
    CHECK_EQ(static_cast<int>(window.check(0x123456)),
             static_cast<int>(PsnStatus::New));
}

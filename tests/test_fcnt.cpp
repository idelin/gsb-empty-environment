#include "test_helpers.hpp"

using namespace lorawan11;
using namespace ltest;

TEST_CASE("recoverFcnt32 classic wrap rule") {
    CHECK_EQ(recoverFcnt32(0, 0), 0u);
    CHECK_EQ(recoverFcnt32(101, 100), 101u);
    CHECK_EQ(recoverFcnt32(256, 256), 256u);

    // Counter wraps from 0xFFFF to 0x0000.
    CHECK_EQ(recoverFcnt32(0x0000, 0x0000FFFEu), 0x00010000u);
    CHECK_EQ(recoverFcnt32(0x0000, 0x0000FFFFu), 0x00010000u);
    CHECK_EQ(recoverFcnt32(0x0001, 0x0000FFFFu), 0x00010001u);

    // Wrap already happened in the high epoch: raw low bits advance.
    CHECK_EQ(recoverFcnt32(0x0006, 0x00010005u), 0x00010006u);
    // Same low bits as the last full counter -> the last counter itself.
    CHECK_EQ(recoverFcnt32(0x0005, 0x00010005u), 0x00010005u);
    // Last counter sits just after an epoch boundary and raw wraps again.
    CHECK_EQ(recoverFcnt32(0x0000, 0x0001FFFEu), 0x00020000u);
}

TEST_CASE("ReplayWindow accepts an ordered stream and rejects duplicates") {
    ReplayWindow window(32);
    CHECK_EQ(window.windowSize(), 32u);
    CHECK(!window.initialized());

    for (uint16_t raw = 0; raw <= 20; ++raw) {
        const FCntDecision decision = window.ingestTruncated(raw);
        CHECK(decision.accepted());
        CHECK_EQ(decision.verdict, FCntVerdict::AcceptedNewHigh);
        CHECK_EQ(decision.fcnt32, static_cast<uint32_t>(raw));
    }
    CHECK_EQ(window.highWater(), 20u);
    CHECK(window.initialized());

    // Retransmission of the most recent frame (confirmed retry) is a replay.
    CHECK_EQ(window.ingestTruncated(20).verdict,
             FCntVerdict::DuplicateReplay);
    // Duplicate of any counter inside the window is detected via the bitmap.
    CHECK_EQ(window.ingestTruncated(19).verdict,
             FCntVerdict::DuplicateReplay);
    CHECK_EQ(window.ingestTruncated(0).verdict,
             FCntVerdict::DuplicateReplay);

    // State did not advance on replays.
    CHECK_EQ(window.highWater(), 20u);
}

TEST_CASE("ReplayWindow handles out-of-order delivery") {
    ReplayWindow window(32);
    for (uint16_t raw = 0; raw <= 10; ++raw) {
        CHECK(window.ingestTruncated(raw).accepted());
    }
    // Frame 11 is lost; frame 12 arrives first.
    CHECK_EQ(window.ingestTruncated(12).verdict,
             FCntVerdict::AcceptedNewHigh);
    // The late frame 11 is inside the window and unseen -> accepted once.
    const FCntDecision late = window.ingestTruncated(11);
    CHECK_EQ(late.verdict, FCntVerdict::AcceptedOutOfOrder);
    CHECK_EQ(late.fcnt32, 11u);
    // Its retransmission is now a duplicate.
    CHECK_EQ(window.ingestTruncated(11).verdict,
             FCntVerdict::DuplicateReplay);
}

TEST_CASE("ReplayWindow rejects counters outside the window floor") {
    ReplayWindow window(16);
    window.checkAndAccept(0);
    CHECK_EQ(window.checkAndAccept(100).verdict,
             FCntVerdict::AcceptedNewHigh);  // big gap clears old bitmap

    CHECK_EQ(window.checkAndAccept(90).verdict,
             FCntVerdict::AcceptedOutOfOrder);  // age 10 < 16
    // 100 - 84 = 16 == window size -> outside the window floor.
    CHECK_EQ(window.checkAndAccept(84).verdict,
             FCntVerdict::StaleOutsideWindow);
    CHECK_EQ(window.checkAndAccept(91).verdict,
             FCntVerdict::AcceptedOutOfOrder);  // age 9
}

TEST_CASE("ReplayWindow stale boundary is window_size inclusive") {
    ReplayWindow window(8);
    window.checkAndAccept(100);  // high = 100, bitmap only age 0
    // age == window size is outside the window.
    CHECK_EQ(window.checkAndAccept(92).verdict,
             FCntVerdict::StaleOutsideWindow);
    CHECK_EQ(window.checkAndAccept(93).verdict,
             FCntVerdict::AcceptedOutOfOrder);  // age 7
    CHECK_EQ(window.checkAndAccept(93).verdict,
             FCntVerdict::DuplicateReplay);
}

TEST_CASE("ReplayWindow resolves 16-bit wrap across epochs") {
    ReplayWindow window(32);
    // Establish the high-water mark just before the 16-bit wrap.
    CHECK_EQ(window.checkAndAccept(0x0000FFFEu).verdict,
             FCntVerdict::AcceptedNewHigh);

    CHECK_EQ(window.ingestTruncated(0xFFFF).fcnt32, 0x0000FFFFu);
    CHECK_EQ(window.ingestTruncated(0x0000).fcnt32, 0x00010000u);
    CHECK_EQ(window.ingestTruncated(0x0001).fcnt32, 0x00010001u);

    // The wrapped frame raw=0 was already accepted; its retry is a replay and
    // must restore to the NEW epoch (0x10000), not the old epoch (0).
    const FCntDecision retry = window.ingestTruncated(0x0000);
    CHECK_EQ(retry.fcnt32, 0x00010000u);
    CHECK_EQ(retry.verdict, FCntVerdict::DuplicateReplay);

    // A frame far behind the high mark but sharing low bits is filtered.
    const FCntDecision oldEpoch = window.checkAndAccept(0x00000005u);
    CHECK_EQ(oldEpoch.verdict, FCntVerdict::StaleOutsideWindow);
}

TEST_CASE("ReplayWindow configuration clamping and reset") {
    ReplayWindow wide(100);
    CHECK_EQ(wide.windowSize(), 64u);
    ReplayWindow zero(0);
    CHECK_EQ(zero.windowSize(), 32u);

    wide.ingestTruncated(1);
    CHECK(wide.initialized());
    wide.reset();
    CHECK(!wide.initialized());
    CHECK_EQ(wide.highWater(), 0u);
    // After reset the first frame becomes the high-water mark.
    CHECK_EQ(wide.ingestTruncated(0x1234).fcnt32, 0x1234u);
    CHECK(wide.isMarked(0x1234));
    CHECK(!wide.isMarked(0x1233));
}

TEST_CASE("restoreTruncated stays in epoch for near-high reordering") {
    ReplayWindow window(32);
    window.checkAndAccept(31);
    // raw 30 is the previous counter in the SAME epoch, not a wrap.
    CHECK_EQ(window.restoreTruncated(30), 30u);
    // raw 0 after high 0xFFFF-ish is resolved to the next epoch.
    ReplayWindow wrap(32);
    wrap.checkAndAccept(0x0000FFFFu);
    CHECK_EQ(wrap.restoreTruncated(0), 0x00010000u);
}

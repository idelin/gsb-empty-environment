#include "test_framework.hpp"

#include "gpon/superframe.hpp"

using namespace gponsec;

GPON_TEST(sfc_accepts_first_and_monotonic_advance) {
    SuperframeMonitor monitor;
    GPON_CHECK_FALSE(monitor.initialized());

    SfcDecision first = monitor.observe(100);
    GPON_CHECK_EQ(first.verdict, SfcVerdict::FirstObservation);
    GPON_CHECK_TRUE(first.accepted());
    GPON_CHECK_TRUE(monitor.initialized());
    GPON_CHECK_EQ(monitor.last(), 100u);

    for (uint32_t sfc = 101; sfc <= 110; ++sfc) {
        SfcDecision decision = monitor.observe(sfc);
        GPON_CHECK_EQ(decision.verdict, SfcVerdict::Accepted);
        GPON_CHECK_TRUE(decision.accepted());
    }
    GPON_CHECK_EQ(monitor.last(), 110u);
    GPON_CHECK_EQ(monitor.wrapEpoch(), 0u);
}

GPON_TEST(sfc_rejects_duplicate_and_stale_replay) {
    SuperframeMonitor monitor;
    monitor.reset(1000);

    GPON_CHECK_EQ(monitor.observe(1001).verdict, SfcVerdict::Accepted);
    // Exact replay of the previous frame.
    SfcDecision replay = monitor.observe(1001);
    GPON_CHECK_EQ(replay.verdict, SfcVerdict::Replayed);
    GPON_CHECK_FALSE(replay.accepted());
    GPON_CHECK_EQ(monitor.last(), 1001u);

    // Older counter from an intercepted/replayed frame.
    SfcDecision stale = monitor.observe(999);
    GPON_CHECK_EQ(stale.verdict, SfcVerdict::StaleCounter);
    GPON_CHECK_FALSE(stale.accepted());
    GPON_CHECK_EQ(monitor.last(), 1001u);

    // A fresh legitimate frame after the rejected replay still advances.
    GPON_CHECK_EQ(monitor.observe(1002).verdict, SfcVerdict::Accepted);
}

GPON_TEST(sfc_accepts_legal_30bit_wrap) {
    SfcPolicy policy;
    policy.wrapTolerance = 8;
    SuperframeMonitor monitor(policy);
    monitor.reset(GPON_SFC_MOD - 2);

    GPON_CHECK_EQ(monitor.observe(GPON_SFC_MOD - 1).verdict, SfcVerdict::Accepted);
    SfcDecision wrap = monitor.observe(0);
    GPON_CHECK_EQ(wrap.verdict, SfcVerdict::AcceptedWrap);
    GPON_CHECK_TRUE(wrap.accepted());
    GPON_CHECK_EQ(monitor.wrapEpoch(), 1u);
    GPON_CHECK_EQ(monitor.last(), 0u);

    GPON_CHECK_EQ(monitor.observe(1).verdict, SfcVerdict::Accepted);
    SfcDecision wrap2 = monitor.observe(4); // modular step 3 from 1
    GPON_CHECK_EQ(wrap2.verdict, SfcVerdict::Accepted);

    // Wrap far outside the tolerance is a rollback/replay attack.
    SfcDecision attack = monitor.observe(2);
    GPON_CHECK_EQ(attack.verdict, SfcVerdict::StaleCounter);
    GPON_CHECK_FALSE(attack.accepted());
}

GPON_TEST(sfc_strict_mode_rejects_any_backward_movement) {
    SfcPolicy policy;
    policy.strictMonotonic = true;
    SuperframeMonitor monitor(policy);
    monitor.reset(GPON_SFC_MOD - 1);

    SfcDecision wrap = monitor.observe(0);
    GPON_CHECK_EQ(wrap.verdict, SfcVerdict::WrapAnomaly);
    GPON_CHECK_FALSE(wrap.accepted());
    GPON_CHECK_EQ(monitor.last(), GPON_SFC_MOD - 1);
}

GPON_TEST(sfc_forward_jump_policy) {
    SfcPolicy policy;
    policy.forwardJumpLimit = 100;
    SuperframeMonitor monitor(policy);
    monitor.reset(0);

    GPON_CHECK_EQ(monitor.observe(100).verdict, SfcVerdict::Accepted);
    SfcDecision jump = monitor.observe(500);
    GPON_CHECK_EQ(jump.verdict, SfcVerdict::JumpTooLarge);
    GPON_CHECK_FALSE(jump.accepted());
    GPON_CHECK_EQ(monitor.last(), 100u);

    GPON_CHECK_EQ(monitor.observe(101).verdict, SfcVerdict::Accepted);
}

GPON_TEST(sfc_is_legal_wrap_step_helper) {
    uint32_t delta = 0;
    GPON_CHECK_TRUE(SuperframeMonitor::isLegalWrapStep(
        GPON_SFC_MOD - 3, 2, 10, delta));
    GPON_CHECK_EQ(delta, 5u);
    GPON_CHECK_FALSE(SuperframeMonitor::isLegalWrapStep(100, 50, 10, delta));
}

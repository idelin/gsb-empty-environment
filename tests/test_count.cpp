#include "test_framework.hpp"
#include "test_util.hpp"

#include "nas5g/count_tracker.hpp"
#include "nas5g/context.hpp"

using namespace nas5g;
using namespace nas5g_test;

NAS_TEST(count_tracker_accepts_initial_and_sequential_counts) {
  NasCountTracker tracker;
  tracker.reset(0);

  NAS_CHECK_EQ(tracker.inspect(0), CountStatus::Initial);
  tracker.commit(0);

  for (uint32_t count = 1; count <= 100; ++count) {
    NAS_CHECK_EQ(tracker.inspect(count), CountStatus::Fresh);
    tracker.commit(count);
  }
  NAS_CHECK_EQ(tracker.lastAccepted(), 100u);
  NAS_CHECK_EQ(tracker.acceptedMessages(), 101u);
}

NAS_TEST(count_tracker_rejects_duplicate_and_stale_replays) {
  NasCountTracker tracker;
  tracker.reset(0);
  for (uint32_t count = 0; count <= 10; ++count) {
    NAS_CHECK_EQ(tracker.inspect(count),
                 count == 0 ? CountStatus::Initial : CountStatus::Fresh);
    tracker.commit(count);
  }

  // Exact replay of the last accepted COUNT.
  NAS_CHECK_EQ(tracker.inspect(10), CountStatus::Duplicate);
  // Replay of an older message.
  NAS_CHECK_EQ(tracker.inspect(5), CountStatus::ReplayOld);
  NAS_CHECK_EQ(tracker.inspect(0), CountStatus::ReplayOld);
  // A duplicate inspection must not move the high-water mark.
  NAS_CHECK_EQ(tracker.lastAccepted(), 10u);
}

NAS_TEST(count_tracker_detects_initial_baseline_mismatch) {
  NasCountTracker tracker;
  tracker.reset(0);
  NAS_CHECK_EQ(tracker.inspect(1), CountStatus::InitialMismatch);
  NAS_CHECK(!tracker.hasAccepted());

  NasCountTracker rekeyed;
  rekeyed.reset(0x1234);
  NAS_CHECK_EQ(rekeyed.inspect(0x1234), CountStatus::Initial);
  NAS_CHECK_EQ(rekeyed.inspect(0), CountStatus::InitialMismatch);
}

NAS_TEST(count_tracker_detects_32bit_overflow_wrap_and_requires_reset) {
  NasCountTracker tracker;  // wrap denied by default
  tracker.reset(0);

  // Simulate a context whose counter is already at the top of the space.
  tracker.commit(0xFFFFFFFEu);
  NAS_CHECK_EQ(tracker.inspect(0xFFFFFFFFu), CountStatus::Fresh);
  tracker.commit(0xFFFFFFFFu);

  // The next COUNT wraps to zero: overflow/replay boundary.
  NAS_CHECK_EQ(tracker.inspect(0), CountStatus::WrapOverflow);
  // Inspection is non-mutating: state stays at the maximum.
  NAS_CHECK_EQ(tracker.lastAccepted(), 0xFFFFFFFFu);
  NAS_CHECK_EQ(tracker.wrapEvents(), 0u);

  // A new security context (Security Mode Command / key change) resets the
  // counter to the baseline and restores acceptance.
  tracker.reset(0);
  NAS_CHECK_EQ(tracker.inspect(0), CountStatus::Initial);
  tracker.commit(0);
  NAS_CHECK_EQ(tracker.lastAccepted(), 0u);
}

NAS_TEST(count_tracker_can_permit_wrap_when_policy_configured) {
  NasCountTracker tracker(/*allowWrap=*/true, 0x7FFFFFFFu);
  tracker.reset(0);
  tracker.commit(0xFFFFFFFFu);
  NAS_CHECK_EQ(tracker.inspect(0), CountStatus::Fresh);
  tracker.commit(0);
  NAS_CHECK_EQ(tracker.lastAccepted(), 0u);
  NAS_CHECK_EQ(tracker.wrapEvents(), 1u);
}

NAS_TEST(count_tracker_enforces_configured_forward_gap) {
  NasCountTracker tracker(false, /*maxForwardDistance=*/4);
  tracker.reset(0);
  tracker.commit(10);  // direct state setup
  NAS_CHECK_EQ(tracker.inspect(14), CountStatus::Fresh);
  NAS_CHECK_EQ(tracker.inspect(15), CountStatus::ReplayOld);
  NAS_CHECK_EQ(tracker.inspect(10), CountStatus::Duplicate);
}

NAS_TEST(count_near_overflow_helper) {
  NAS_CHECK(!NasCountTracker::isNearOverflow(0xFFFF0000u));
  NAS_CHECK(NasCountTracker::isNearOverflow(0xFFFFFF00u));
  NAS_CHECK(NasCountTracker::isNearOverflow(0xFFFFFFFFu));
}

NAS_TEST(security_context_maintains_independent_direction_counters) {
  NasSecurityContext context = makeContext();
  NAS_CHECK(context.established);
  NAS_CHECK_EQ(context.generation, 1u);

  NAS_CHECK_EQ(context.uplinkCount.inspect(0), CountStatus::Initial);
  NAS_CHECK_EQ(context.downlinkCount.inspect(0), CountStatus::Initial);

  context.uplinkCount.commit(0);
  NAS_CHECK_EQ(context.uplinkCount.inspect(0), CountStatus::Duplicate);
  // Downlink counter is unaffected by uplink progress.
  NAS_CHECK_EQ(context.downlinkCount.inspect(0), CountStatus::Initial);

  context.establish(makeKey(0x70), AlgorithmSelection{}, 0);
  NAS_CHECK_EQ(context.generation, 2u);
  NAS_CHECK(!context.uplinkCount.hasAccepted());
  NAS_CHECK(!context.downlinkCount.hasAccepted());
}

#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <limits>
#include <utility>

using namespace uwb_sts;
using namespace uwb_test;

namespace {

constexpr const char* kPeerId = "digital-key-A7";

RangingFrameInput validFrame(const StsFrameConfig& config, std::uint32_t lower) {
    RangingFrameInput frame;
    frame.peer_id = kPeerId;
    frame.config = config;
    frame.v_upper = testUpper();
    frame.v_lower = lower;
    frame.sts_captured = createStsFrame(testKey(), testUpper(), lower, config).sts;
    frame.frame_time_ns = 0;
    frame.arrival_ns = 1'000'000;
    frame.timestamps = makeTwr(10); // ~3.0 m
    frame.has_sts_correlation_tof = true;
    frame.sts_correlation_tof_ns = 10;
    return frame;
}

RangingGuard makeGuard(TimingPolicy policy = strictPolicy(),
                      std::uint32_t ceiling = std::numeric_limits<std::uint32_t>::max()) {
    RangingGuard guard(std::move(policy));
    if (!guard.registerPeer(kPeerId, testKey(), testUpper(), ceiling)) {
        std::abort();
    }
    return guard;
}

} // namespace

UWB_TEST_CASE(twr_tof_math_and_ordering) {
    std::int64_t tof = -1;
    UWB_CHECK(computeTofNs(makeTwr(123, 7000), tof));
    UWB_CHECK_EQ(tof, 123);

    RangingTimestamps disordered{0, 100, 50, 200};
    UWB_CHECK(!computeTofNs(disordered, tof));

    RangingTimestamps negative_propagation{10, 0, 100, 110};
    UWB_CHECK(!computeTofNs(negative_propagation, tof));
}

UWB_TEST_CASE(guard_accepts_legitimate_sp3_multi_segment_frame) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp3, {2, 1, 2});
    UWB_CHECK(config.isValid());

    RangingFrameInput frame = validFrame(config, 1);
    const Verdict verdict = guard.verify(frame);

    UWB_CHECK(verdict.accepted);
    UWB_CHECK_EQ(verdict.reason, RejectReason::None);
    UWB_CHECK_EQ(verdict.tof_ns, 10);
    UWB_CHECK(verdict.distance_m > 2.99 && verdict.distance_m < 3.01);
    UWB_CHECK_EQ(verdict.accepted_v_lower, 1u);
    UWB_CHECK_EQ(guard.lastAcceptedCounter(kPeerId), 1u);

    // Multi-segment layout mapping: segment 0 carries counters 1..2 (32 B),
    // segment 1 counter 3 (16 B), segment 2 counters 4..5 (32 B).
    UWB_CHECK_EQ(hexEncode(frame.sts_captured.data() + 0, 16),
                 hexEncode(deriveStsBlock(testKey(), testUpper(), 1)));
    UWB_CHECK_EQ(hexEncode(frame.sts_captured.data() + 16, 16),
                 hexEncode(deriveStsBlock(testKey(), testUpper(), 2)));
    UWB_CHECK_EQ(hexEncode(frame.sts_captured.data() + 32, 16),
                 hexEncode(deriveStsBlock(testKey(), testUpper(), 3)));
    UWB_CHECK_EQ(hexEncode(frame.sts_captured.data() + 48, 16),
                 hexEncode(deriveStsBlock(testKey(), testUpper(), 4)));
    UWB_CHECK_EQ(hexEncode(frame.sts_captured.data() + 64, 16),
                 hexEncode(deriveStsBlock(testKey(), testUpper(), 5)));
}

UWB_TEST_CASE(guard_end_to_end_drbg_known_answer) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {2});
    RangingFrameInput frame = validFrame(config, 1);
    // Hard-coded independently computed AES-128-CTR blocks (see test_drbg).
    frame.sts_captured = hexDecode(
        "93e3cc7525121b934ef608c1537c1159"
        "0605682633f55fc5385c0d45add86d35").value();

    const Verdict verdict = guard.verify(frame);
    UWB_CHECK(verdict.accepted);
    UWB_CHECK_EQ(verdict.reason, RejectReason::None);
}

UWB_TEST_CASE(guard_rejects_sp0_downgrade_under_high_security) {
    {
        RangingGuard guard = makeGuard();
        const StsFrameConfig sp0 = makeCanonicalConfig(StsMode::Sp0, {});
        RangingFrameInput frame = validFrame(sp0, 1);

        const Verdict verdict = guard.verify(frame);
        UWB_CHECK(!verdict.accepted);
        UWB_CHECK_EQ(verdict.reason, RejectReason::Sp0Downgrade);
        UWB_CHECK_EQ(guard.lastAcceptedCounter(kPeerId), 0u); // state untouched
    }
    {
        // Explicit policy opt-in accepts authenticated-less SP0 for legacy peers.
        TimingPolicy policy = strictPolicy();
        policy.reject_sp0 = false;
        policy.minimum_mode = StsMode::Sp0;
        RangingGuard guard = makeGuard(policy);
        const StsFrameConfig sp0 = makeCanonicalConfig(StsMode::Sp0, {});
        RangingFrameInput frame = validFrame(sp0, 1);

        const Verdict verdict = guard.verify(frame);
        UWB_CHECK(verdict.accepted);
        UWB_CHECK_EQ(verdict.reason, RejectReason::None);
        UWB_CHECK_EQ(guard.lastAcceptedCounter(kPeerId), 1u);
    }
}

UWB_TEST_CASE(guard_blocks_replay_frames_and_duplicate_counters) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    RangingFrameInput first = validFrame(config, 1);
    UWB_CHECK(guard.verify(first).accepted);

    const Verdict replayed = guard.verify(first); // exact captured frame replay
    UWB_CHECK(!replayed.accepted);
    UWB_CHECK_EQ(replayed.reason, RejectReason::ReplayFrame);

    RangingFrameInput duplicate_counter = validFrame(config, 1);
    UWB_CHECK_EQ(guard.verify(duplicate_counter).reason, RejectReason::ReplayFrame);

    RangingFrameInput next = validFrame(config, 2);
    const Verdict next_verdict = guard.verify(next);
    UWB_CHECK(next_verdict.accepted);
}

UWB_TEST_CASE(guard_enforces_strict_monotonicity_and_wrap_reuse) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    UWB_CHECK(guard.verify(validFrame(config, 1)).accepted);

    const Verdict rollback_to_zero = guard.verify(validFrame(config, 0));
    UWB_CHECK_EQ(rollback_to_zero.reason, RejectReason::CounterNotMonotonic);

    const std::uint32_t near_wrap = 0xFFFFFFF0u;
    UWB_CHECK(guard.verify(validFrame(config, near_wrap)).accepted);

    // A small counter presented after the near-wrap high-water mark is a
    // wrap-around / recycled counter reuse attempt.
    const Verdict wrap_reuse = guard.verify(validFrame(config, 5));
    UWB_CHECK_EQ(wrap_reuse.reason, RejectReason::CounterNotMonotonic);
}

UWB_TEST_CASE(guard_enforces_32bit_upper_lock) {
    RangingGuard guard = makeGuard(strictPolicy(), 0x00000100u);
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    UWB_CHECK(guard.verify(validFrame(config, 0x100u)).accepted);

    const Verdict beyond_lock = guard.verify(validFrame(config, 0x101u));
    UWB_CHECK_EQ(beyond_lock.reason, RejectReason::CounterLockExceeded);

    const Verdict locked_counter_replay = guard.verify(validFrame(config, 0x100u));
    UWB_CHECK_EQ(locked_counter_replay.reason, RejectReason::ReplayFrame);
}

UWB_TEST_CASE(peer_counter_guard_unit_rules) {
    PeerState peer(kPeerId, testKey(), testUpper(),
                   std::numeric_limits<std::uint32_t>::max());

    UWB_CHECK_EQ(peer.checkCounter(0xFFFFFFFFu, 2), CounterStatus::BlockSpanOverflow);
    UWB_CHECK_EQ(peer.checkCounter(0xFFFFFFFEu, 2), CounterStatus::Ok);
    UWB_CHECK_EQ(peer.checkCounter(1, 1), CounterStatus::Ok);

    peer.commitCounter(10);
    UWB_CHECK_EQ(peer.checkCounter(10, 1), CounterStatus::DuplicateReplay);
    UWB_CHECK_EQ(peer.checkCounter(9, 1), CounterStatus::NotMonotonic);
    UWB_CHECK_EQ(peer.checkCounter(11, 1), CounterStatus::Ok);

    PeerState locked(kPeerId, testKey(), testUpper(), 0x42u);
    UWB_CHECK_EQ(locked.checkCounter(0x42u, 1), CounterStatus::Ok);
    UWB_CHECK_EQ(locked.checkCounter(0x43u, 1), CounterStatus::LockExceeded);
}

UWB_TEST_CASE(guard_rejects_cross_session_prefix_mixing) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});
    RangingFrameInput frame = validFrame(config, 1);
    frame.v_upper = hexArray<12>("ffffffffffffffffffffffff");

    const Verdict verdict = guard.verify(frame);
    UWB_CHECK(!verdict.accepted);
    UWB_CHECK_EQ(verdict.reason, RejectReason::PrefixMismatch);
}

UWB_TEST_CASE(guard_rejects_tampered_sts_and_does_not_commit) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    RangingFrameInput tampered = validFrame(config, 1);
    tampered.sts_captured[0] ^= 0x01u;
    UWB_CHECK_EQ(guard.verify(tampered).reason, RejectReason::StsMismatch);

    RangingFrameInput wrong_length = validFrame(config, 1);
    wrong_length.sts_captured.pop_back();
    UWB_CHECK_EQ(guard.verify(wrong_length).reason, RejectReason::StsMismatch);

    // Failed verification must not consume counter 1.
    UWB_CHECK(guard.verify(validFrame(config, 1)).accepted);
}

UWB_TEST_CASE(guard_rejects_unknown_peer) {
    RangingGuard guard = makeGuard();
    RangingFrameInput frame = validFrame(makeCanonicalConfig(StsMode::Sp1, {1}), 1);
    frame.peer_id = "stranger-device";
    UWB_CHECK_EQ(guard.verify(frame).reason, RejectReason::UnknownPeer);
    UWB_CHECK(!guard.hasPeer("stranger-device"));
}

UWB_TEST_CASE(guard_isolates_per_peer_counter_state) {
    TimingPolicy policy = strictPolicy();
    RangingGuard guard(std::move(policy));
    const VUpper upper_a = testUpper();
    const VUpper upper_b = hexArray<12>("aabbccddeeff001122334455");
    UWB_CHECK(guard.registerPeer("key-A", testKey(), upper_a));
    UWB_CHECK(guard.registerPeer("key-B", testKey(), upper_b));

    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    RangingFrameInput frame_a = validFrame(config, 1);
    frame_a.peer_id = "key-A";
    frame_a.v_upper = upper_a;
    frame_a.sts_captured = createStsFrame(testKey(), upper_a, 1, config).sts;

    RangingFrameInput frame_b = validFrame(config, 1);
    frame_b.peer_id = "key-B";
    frame_b.v_upper = upper_b;
    frame_b.sts_captured = createStsFrame(testKey(), upper_b, 1, config).sts;

    UWB_CHECK(guard.verify(frame_a).accepted);
    UWB_CHECK(guard.verify(frame_b).accepted);
    UWB_CHECK_EQ(guard.lastAcceptedCounter("key-A"), 1u);
    UWB_CHECK_EQ(guard.lastAcceptedCounter("key-B"), 1u);

    // A frame presenting key-B's prefix under key-A's id is a cross-session mix.
    RangingFrameInput mixed = frame_a;
    mixed.v_upper = upper_b;
    UWB_CHECK_EQ(guard.verify(mixed).reason, RejectReason::PrefixMismatch);

    UWB_CHECK(guard.unregisterPeer("key-B"));
    UWB_CHECK(!guard.hasPeer("key-B"));
    UWB_CHECK_EQ(guard.verify(frame_b).reason, RejectReason::UnknownPeer);
}

UWB_TEST_CASE(guard_blocks_relay_delay_beyond_distance_window) {
    TimingPolicy policy = strictPolicy();
    policy.max_tof_ns = 200; // ~60 m ceiling
    RangingGuard guard = makeGuard(policy);
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    RangingFrameInput relay = validFrame(config, 1);
    relay.timestamps = makeTwr(400); // ~120 m propagation, classic relay extra delay
    relay.sts_correlation_tof_ns = 400;
    UWB_CHECK_EQ(guard.verify(relay).reason, RejectReason::TimingWindowExceeded);

    RangingFrameInput boundary = validFrame(config, 1);
    boundary.timestamps = makeTwr(200);
    boundary.sts_correlation_tof_ns = 200;
    UWB_CHECK(guard.verify(boundary).accepted); // inclusive window edge

    RangingFrameInput beyond = validFrame(config, 2);
    beyond.timestamps = makeTwr(201);
    beyond.sts_correlation_tof_ns = 201;
    UWB_CHECK_EQ(guard.verify(beyond).reason, RejectReason::TimingWindowExceeded);
}

UWB_TEST_CASE(guard_enforces_sts_twr_consistency_window) {
    RangingGuard guard = makeGuard(); // window = 8 ns
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    RangingFrameInput inconsistent = validFrame(config, 1);
    inconsistent.sts_correlation_tof_ns = 30; // TWR says 10 ns -> delta 20 ns
    UWB_CHECK_EQ(guard.verify(inconsistent).reason,
                 RejectReason::TimingConsistencyMismatch);

    RangingFrameInput at_edge = validFrame(config, 1);
    at_edge.sts_correlation_tof_ns = 18; // delta exactly 8 ns
    UWB_CHECK(guard.verify(at_edge).accepted);
}

UWB_TEST_CASE(guard_intercepts_ed_lc_pre_postamble_timing_anomalies) {
    RangingGuard guard = makeGuard(); // tolerance = 16 ns
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp3, {1, 1, 1});

    RangingFrameInput early_ed = validFrame(config, 1);
    early_ed.pulse.preamble_ed_residual_ns = -32; // detect far too early
    UWB_CHECK_EQ(guard.verify(early_ed).reason, RejectReason::EdLcAnomaly);

    RangingFrameInput late_lc = validFrame(config, 1);
    late_lc.pulse.preamble_lc_residual_ns = 24; // commit far too late
    UWB_CHECK_EQ(guard.verify(late_lc).reason, RejectReason::EdLcAnomaly);

    RangingFrameInput post_ed = validFrame(config, 1);
    post_ed.pulse.postamble_ed_residual_ns = 20;
    UWB_CHECK_EQ(guard.verify(post_ed).reason, RejectReason::EdLcAnomaly);

    RangingFrameInput post_lc = validFrame(config, 1);
    post_lc.pulse.postamble_lc_residual_ns = -24;
    UWB_CHECK_EQ(guard.verify(post_lc).reason, RejectReason::EdLcAnomaly);

    RangingFrameInput at_tolerance = validFrame(config, 1);
    at_tolerance.pulse.preamble_ed_residual_ns = 16;
    at_tolerance.pulse.preamble_lc_residual_ns = -16;
    at_tolerance.pulse.postamble_ed_residual_ns = 16;
    at_tolerance.pulse.postamble_lc_residual_ns = -16;
    UWB_CHECK(guard.verify(at_tolerance).accepted); // inclusive tolerance edge
}

UWB_TEST_CASE(guard_enforces_frame_freshness_and_can_disable) {
    TimingPolicy policy = strictPolicy();
    RangingGuard guard = makeGuard(policy);
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});

    RangingFrameInput stale = validFrame(config, 1);
    stale.arrival_ns = stale.frame_time_ns + 20'000'000'000LL; // 20 s > 10 s
    UWB_CHECK_EQ(guard.verify(stale).reason, RejectReason::StaleFrame);

    policy.enforce_freshness = false;
    guard.setPolicy(policy);
    UWB_CHECK(guard.verify(stale).accepted);
}

UWB_TEST_CASE(guard_rejects_malformed_timestamp_exchange) {
    RangingGuard guard = makeGuard();
    const StsFrameConfig config = makeCanonicalConfig(StsMode::Sp1, {1});
    RangingFrameInput frame = validFrame(config, 1);
    frame.timestamps = RangingTimestamps{100, 50, 60, 200};
    UWB_CHECK_EQ(guard.verify(frame).reason, RejectReason::TimingInvalid);
}

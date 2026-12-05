#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <utility>

using namespace eigrpsec;
using namespace eigrpsec_test;

namespace {

KValues defaultK() {
    KValues values;
    values.k = {1, 0, 1, 0, 0, 0};
    values.holdTimeSeconds = 15;
    return values;
}

Key testKey(uint32_t id = 1, const std::string& secret = "test-secret") {
    return makeKey(id, secret);
}

AdjacencyGuard makeGuard(uint16_t asn = 100, uint16_t vrid = 0,
                         const KValues& k = defaultK(), Key key = testKey()) {
    GuardConfig config;
    config.localAsn = asn;
    config.localVrid = vrid;
    config.localK = k;
    AdjacencyGuard guard(config);
    guard.addKey(std::move(key));
    return guard;
}

std::vector<uint8_t> helloPacket(const Key& key, const IpAddress& source,
                                 uint32_t sequence = 0, const KValues& k = defaultK(),
                                 uint16_t holdSeconds = 15, uint32_t flags = 0,
                                 uint32_t ack = 0, uint16_t asn = 100, uint16_t vrid = 0,
                                 uint32_t keySequence = 1) {
    EigrpHeader header =
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello), flags, sequence, ack, asn, vrid);
    KValues withHold = k;
    withHold.holdTimeSeconds = holdSeconds;
    return signEigrpPacket(header, {makeParametersTlv(withHold)}, source, key, keySequence);
}

std::vector<uint8_t> initUpdatePacket(const Key& key, const IpAddress& source,
                                      uint32_t sequence, uint32_t flags = kFlagInit,
                                      uint32_t ack = 0, uint16_t asn = 100, uint16_t vrid = 0,
                                      uint32_t keySequence = 1,
                                      const std::vector<Tlv>& tlvs = {makeRouteTlv()}) {
    EigrpHeader header =
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Update), flags, sequence, ack, asn, vrid);
    return signEigrpPacket(header, tlvs, source, key, keySequence);
}

std::vector<uint8_t> goodbyePacket(const Key& key, const IpAddress& source,
                                   uint32_t sequence, uint16_t asn = 100, uint16_t vrid = 0,
                                   uint32_t keySequence = 1) {
    KValues goodbye;
    goodbye.k.fill(0xff);
    goodbye.holdTimeSeconds = 15;
    EigrpHeader header =
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello), 0, sequence, 0, asn, vrid);
    return signEigrpPacket(header, {makeParametersTlv(goodbye)}, source, key, keySequence);
}

std::vector<uint8_t> unsignedHello(const IpAddress& source, const KValues& k = defaultK(),
                                  uint16_t holdSeconds = 15) {
    (void)source; // Caller supplies the source address to handlePacket().
    KValues withHold = k;
    withHold.holdTimeSeconds = holdSeconds;
    EigrpHeader header = makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello));
    return buildUnsignedPacket(header, {makeParametersTlv(withHold)});
}

NeighborKey keyA(uint16_t asn = 100, uint16_t vrid = 0) {
    return makeNeighborKey(srcA(), asn, vrid);
}

} // namespace

EIGRP_TEST_CASE(neighbor_pending_to_up_with_matching_k_as_vrid) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();

    const std::vector<uint8_t> hello = helloPacket(key, srcA());
    const GuardDecision decision = guard.handlePacket(hello, srcA(), 1000);

    CHECK(decision.accepted);
    CHECK_EQ(decision.reason, RejectReason::None);
    CHECK_EQ(decision.stateBefore, NeighborState::Pending);
    CHECK_EQ(decision.stateAfter, NeighborState::Up);
    CHECK(decision.event == "established");
    CHECK(decision.stateChanged);
    CHECK(decision.timerRefreshed);

    const NeighborContext* context = guard.findNeighbor(keyA());
    CHECK(context != nullptr);
    if (context != nullptr) {
        CHECK_EQ(context->state, NeighborState::Up);
        CHECK_EQ(context->lastSeenMs, uint64_t{1000});
        CHECK_EQ(context->holdDeadlineMs, uint64_t{16000}); // 1000 + 15s
        CHECK_EQ(context->acceptedPackets, uint64_t{1});
        CHECK_EQ(context->lastHoldTimeSeconds, uint16_t{15});
        CHECK(context->peerK == defaultK());
    }
}

EIGRP_TEST_CASE(unauthenticated_packets_never_establish_or_refresh_timer) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();

    // Unsigned Hello from an unknown neighbor: rejected, stays Pending, no timer.
    const GuardDecision first = guard.handlePacket(unsignedHello(srcA()), srcA(), 1000);
    CHECK(!first.accepted);
    CHECK_EQ(first.reason, RejectReason::MissingAuthentication);
    const NeighborContext* pending = guard.findNeighbor(keyA());
    CHECK(pending != nullptr);
    if (pending != nullptr) {
        CHECK_EQ(pending->state, NeighborState::Pending);
        CHECK_EQ(pending->holdDeadlineMs, uint64_t{0});
        CHECK_EQ(pending->lastSeenMs, uint64_t{0});
        CHECK_EQ(pending->rejectedPackets, uint64_t{1});
    }

    // Legitimate authenticated Hello establishes at t=5000, deadline 20000.
    const GuardDecision established =
        guard.handlePacket(helloPacket(key, srcA()), srcA(), 5000);
    CHECK(established.accepted);
    CHECK_EQ(established.stateAfter, NeighborState::Up);

    // Unsigned Hello at t=19000 must not extend the deadline.
    const GuardDecision attack = guard.handlePacket(unsignedHello(srcA()), srcA(), 19000);
    CHECK_EQ(attack.reason, RejectReason::MissingAuthentication);
    const NeighborContext* up = guard.findNeighbor(keyA());
    CHECK(up != nullptr);
    if (up != nullptr) {
        CHECK_EQ(up->state, NeighborState::Up);
        CHECK_EQ(up->holdDeadlineMs, uint64_t{20000});
        CHECK_EQ(up->lastSeenMs, uint64_t{5000});
    }

    // Hold timer still expires at the original deadline.
    CHECK_EQ(guard.expireHoldTimers(19999), std::size_t{0});
    CHECK_EQ(guard.expireHoldTimers(20000), std::size_t{1});
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Down);
}

EIGRP_TEST_CASE(k_values_as_and_vrid_mismatch_have_explicit_reasons) {
    AdjacencyGuard guard = makeGuard(100, 0, defaultK());
    const Key key = testKey();

    // K3 differs (peer K3=2 vs local K3=1).
    KValues badK = defaultK();
    badK.k[2] = 2;
    const GuardDecision kDecision =
        guard.handlePacket(helloPacket(key, srcA(), 0, badK), srcA(), 100);
    CHECK(!kDecision.accepted);
    CHECK_EQ(kDecision.reason, RejectReason::KValueMismatch);
    CHECK(kDecision.detail.find("K3") != std::string::npos);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Pending);
    CHECK_EQ(guard.findNeighbor(keyA())->holdDeadlineMs, uint64_t{0});

    // AS mismatch (packet signed with AS 200, local AS 100).
    const GuardDecision asDecision =
        guard.handlePacket(helloPacket(key, srcA(), 0, defaultK(), 15, 0, 0, 200),
                           srcA(), 100);
    CHECK_EQ(asDecision.reason, RejectReason::AsMismatch);
    CHECK(asDecision.detail.find("AS 200") != std::string::npos);

    // VRID mismatch (local VRID 7, packet VRID 0).
    AdjacencyGuard vridGuard = makeGuard(100, 7, defaultK());
    const GuardDecision vridDecision =
        vridGuard.handlePacket(helloPacket(key, srcA(), 0, defaultK(), 15, 0, 0, 100, 0),
                               srcA(), 100);
    CHECK_EQ(vridDecision.reason, RejectReason::VridMismatch);
}

EIGRP_TEST_CASE(forged_goodbye_and_init_never_reset_up_neighbor) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 0).accepted);

    // Unauthenticated Goodbye (K=255 marker) from the attacker.
    KValues goodbyeK;
    goodbyeK.k.fill(0xff);
    const GuardDecision fakeGoodbye =
        guard.handlePacket(unsignedHello(srcA(), goodbyeK), srcA(), 1000);
    CHECK_EQ(fakeGoodbye.reason, RejectReason::MissingAuthentication);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Up);

    // Unauthenticated Init Update.
    const std::vector<uint8_t> fakeInit = buildUnsignedPacket(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Update), kFlagInit, 1), {makeRouteTlv()});
    const GuardDecision fakeInitDecision = guard.handlePacket(fakeInit, srcA(), 1100);
    CHECK_EQ(fakeInitDecision.reason, RejectReason::MissingAuthentication);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Up);
    CHECK(!guard.findNeighbor(keyA())->triggerSequenceInitialized);

    // Signed but tampered Goodbye with checksum repaired still fails HMAC.
    std::vector<uint8_t> tamperedGoodbye = goodbyePacket(key, srcA(), 5);
    tamperedGoodbye[60] ^= 0x01;
    patchEigrpChecksum(tamperedGoodbye);
    const GuardDecision tamperedDecision =
        guard.handlePacket(tamperedGoodbye, srcA(), 1200);
    CHECK_EQ(tamperedDecision.reason, RejectReason::BadDigest);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Up);
    CHECK_EQ(guard.findNeighbor(keyA())->acceptedPackets, uint64_t{1});
}

EIGRP_TEST_CASE(replayed_init_and_goodbye_rejected_no_tearing) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 0).accepted);

    // Fresh Init Update sequence 1 is accepted and advances the watermark.
    const std::vector<uint8_t> init1 = initUpdatePacket(key, srcA(), 1);
    const GuardDecision init1Decision = guard.handlePacket(init1, srcA(), 1000);
    CHECK(init1Decision.accepted);
    CHECK(init1Decision.event == "init-resync");
    CHECK_EQ(guard.findNeighbor(keyA())->triggerSequenceHigh, uint32_t{1});
    CHECK_EQ(guard.findNeighbor(keyA())->holdDeadlineMs, uint64_t{16000});

    // Exact replay of the captured Init at t=2000 is stale and must not
    // refresh the timer or change state.
    const GuardDecision replayInit = guard.handlePacket(init1, srcA(), 2000);
    CHECK(!replayInit.accepted);
    CHECK_EQ(replayInit.reason, RejectReason::StaleSequence);
    CHECK(replayInit.event == "replayed");
    CHECK_EQ(replayInit.stateAfter, NeighborState::Up);
    CHECK_EQ(guard.findNeighbor(keyA())->triggerSequenceHigh, uint32_t{1});
    CHECK_EQ(guard.findNeighbor(keyA())->holdDeadlineMs, uint64_t{16000});
    CHECK_EQ(guard.findNeighbor(keyA())->acceptedPackets, uint64_t{2});

    // Fresh Init sequence 2 advances again; old sequence 1 is still rejected.
    CHECK(guard.handlePacket(initUpdatePacket(key, srcA(), 2), srcA(), 3000).accepted);
    CHECK_EQ(guard.handlePacket(init1, srcA(), 3100).reason, RejectReason::StaleSequence);

    // A replayed old Goodbye (sequence 1) cannot tear down the Up adjacency.
    const GuardDecision oldGoodbye =
        guard.handlePacket(goodbyePacket(key, srcA(), 1), srcA(), 4000);
    CHECK_EQ(oldGoodbye.reason, RejectReason::StaleSequence);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Up);

    // A fresh Goodbye with sequence 3 is valid and tears the adjacency down.
    const std::vector<uint8_t> goodbye3 = goodbyePacket(key, srcA(), 3);
    const GuardDecision goodbyeDecision = guard.handlePacket(goodbye3, srcA(), 5000);
    CHECK(goodbyeDecision.accepted);
    CHECK(goodbyeDecision.event == "goodbye");
    CHECK(goodbyeDecision.stateChanged);
    CHECK_EQ(goodbyeDecision.stateAfter, NeighborState::Down);
    CHECK_EQ(guard.findNeighbor(keyA())->holdDeadlineMs, uint64_t{0});

    // Replaying the same Goodbye after teardown is still rejected by the
    // persistent watermark and does not flap the state.
    const GuardDecision goodbyeReplay = guard.handlePacket(goodbye3, srcA(), 5100);
    CHECK_EQ(goodbyeReplay.reason, RejectReason::StaleSequence);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Down);

    // A fresh authenticated Hello re-establishes the adjacency; a new
    // high-sequence Init is accepted under the persistent watermark.
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 6000).accepted);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Up);
    CHECK(guard.handlePacket(initUpdatePacket(key, srcA(), 4), srcA(), 6100).accepted);
    CHECK_EQ(guard.handlePacket(initUpdatePacket(key, srcA(), 4), srcA(), 6200).reason,
             RejectReason::StaleSequence);
}

EIGRP_TEST_CASE(cr_mode_sequence_replay_tracked) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 0).accepted);

    const std::vector<uint8_t> crUpdate =
        initUpdatePacket(key, srcA(), 10, kFlagCr, 0, 100, 0, 1, {makeRouteTlv()});
    const GuardDecision first = guard.handlePacket(crUpdate, srcA(), 1000);
    CHECK(first.accepted);
    CHECK_EQ(guard.findNeighbor(keyA())->crSequenceHigh, uint32_t{10});

    const GuardDecision replay = guard.handlePacket(crUpdate, srcA(), 1100);
    CHECK_EQ(replay.reason, RejectReason::StaleCrSequence);
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Up);
}

EIGRP_TEST_CASE(ack_value_expectation_validated) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    const NeighborKey neighbor = keyA();
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 0).accepted);

    // This router has only sent reliable sequence 1.
    guard.noteOutgoingSequence(neighbor, 1);

    const std::vector<uint8_t> badAckHello =
        helloPacket(key, srcA(), 0, defaultK(), 15, 0, /*ack=*/5);
    const GuardDecision badAck = guard.handlePacket(badAckHello, srcA(), 1000);
    CHECK_EQ(badAck.reason, RejectReason::InvalidAck);
    CHECK_EQ(guard.findNeighbor(neighbor)->state, NeighborState::Up);
    CHECK_EQ(guard.findNeighbor(neighbor)->holdDeadlineMs, uint64_t{15000});

    // A plausible Ack (== our sent high sequence) is accepted.
    const std::vector<uint8_t> goodAckHello =
        helloPacket(key, srcA(), 0, defaultK(), 15, 0, /*ack=*/1);
    CHECK(guard.handlePacket(goodAckHello, srcA(), 1100).accepted);
}

EIGRP_TEST_CASE(source_spoofing_breaks_hmac_binding_and_isolation) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 0).accepted);

    // Capture a valid signed Init from 10.0.0.2.
    const std::vector<uint8_t> initFromA = initUpdatePacket(key, srcA(), 1);

    // Re-inject the identical EIGRP payload claiming source 10.0.0.9.
    const GuardDecision spoofed = guard.handlePacket(initFromA, srcB(), 1000);
    CHECK(!spoofed.accepted);
    CHECK_EQ(spoofed.reason, RejectReason::BadDigest);
    CHECK(spoofed.key == makeNeighborKey(srcB(), 100, 0));

    // The legitimate 10.0.0.2 adjacency is untouched.
    const NeighborContext* a = guard.findNeighbor(keyA());
    CHECK_EQ(a->state, NeighborState::Up);
    CHECK_EQ(a->acceptedPackets, uint64_t{1});
    const NeighborContext* b = guard.findNeighbor(makeNeighborKey(srcB(), 100, 0));
    CHECK(b != nullptr);
    CHECK_EQ(b->state, NeighborState::Pending);
    CHECK_EQ(b->lastRejectReason, RejectReason::BadDigest);
}

EIGRP_TEST_CASE(ipv6_neighbor_identity_and_binding) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();

    const std::vector<uint8_t> helloV6 = helloPacket(key, srcV6());
    const GuardDecision decision = guard.handlePacket(helloV6, srcV6(), 1000);
    CHECK(decision.accepted);
    CHECK_EQ(decision.stateAfter, NeighborState::Up);
    CHECK(guard.findNeighbor(makeNeighborKey(srcV6(), 100, 0)) != nullptr);
}

EIGRP_TEST_CASE(multi_key_rotation_through_state_machine) {
    GuardConfig config;
    config.localAsn = 100;
    config.localVrid = 0;
    config.localK = defaultK();
    AdjacencyGuard guard(config);
    Key key1 = makeKey(1, "rot-key-1", 0, 1000);
    Key key2 = makeKey(2, "rot-key-2", 500, 5000);
    guard.addKey(key1);
    guard.addKey(key2);

    const NeighborKey neighbor = keyA();

    // t=100: key 1 establishes the adjacency.
    CHECK(guard.handlePacket(helloPacket(key1, srcA(), 0, defaultK(), 15, 0, 0, 100, 0, 1),
                             srcA(), 100)
              .accepted);
    CHECK_EQ(guard.findNeighbor(neighbor)->state, NeighborState::Up);

    // t=700 overlap: key 2 refreshes the adjacency.
    const GuardDecision rotate =
        guard.handlePacket(helloPacket(key2, srcA(), 0, defaultK(), 15, 0, 0, 100, 0, 2),
                           srcA(), 700);
    CHECK(rotate.accepted);
    CHECK_EQ(guard.findNeighbor(neighbor)->holdDeadlineMs, uint64_t{15700});

    // t=1200: old key 1 expired -> rejected, timer not extended.
    const GuardDecision expiredKey =
        guard.handlePacket(helloPacket(key1, srcA(), 0, defaultK(), 15, 0, 0, 100, 0, 3),
                           srcA(), 1200);
    CHECK_EQ(expiredKey.reason, RejectReason::KeyOutsideValidityWindow);
    CHECK_EQ(guard.findNeighbor(neighbor)->holdDeadlineMs, uint64_t{15700});

    // Unknown key id is rejected explicitly.
    const Key key9 = makeKey(9, "nope");
    const GuardDecision unknown =
        guard.handlePacket(helloPacket(key9, srcA(), 0, defaultK(), 15, 0, 0, 100, 0, 4),
                           srcA(), 1200);
    CHECK_EQ(unknown.reason, RejectReason::UnknownKeyId);

    // t=1200: key 2 continues to accept and refreshes the timer.
    const GuardDecision newKey =
        guard.handlePacket(helloPacket(key2, srcA(), 0, defaultK(), 15, 0, 0, 100, 0, 5),
                           srcA(), 1200);
    CHECK(newKey.accepted);
    CHECK_EQ(guard.findNeighbor(neighbor)->holdDeadlineMs, uint64_t{16200});
    CHECK_EQ(guard.findNeighbor(neighbor)->lastAuthKeySequence, uint32_t{5});
}

EIGRP_TEST_CASE(route_updates_enter_state_machine_only_after_auth) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    CHECK(guard.handlePacket(helloPacket(key, srcA()), srcA(), 0).accepted);

    std::vector<Tlv> routeTlvs = {
        makeRouteTlv(kTlvIpv4InternalRoutes, {10, 0, 0, 0, 24}),
        makeRouteTlv(kTlvIpv4ExternalRoutes, {172, 16, 0, 0, 16}),
    };
    const std::vector<uint8_t> update =
        initUpdatePacket(key, srcA(), 1, kFlagInit, 0, 100, 0, 1, routeTlvs);
    const GuardDecision decision = guard.handlePacket(update, srcA(), 1000);
    CHECK(decision.accepted);
    CHECK_EQ(guard.findNeighbor(keyA())->routeUpdatePacketsAccepted, uint64_t{1});

    // Unauthenticated route Update is not counted.
    const std::vector<uint8_t> unsignedUpdate =
        buildUnsignedPacket(makeHeader(static_cast<uint8_t>(EigrpOpcode::Update), 0, 2),
                            routeTlvs);
    CHECK_EQ(guard.handlePacket(unsignedUpdate, srcA(), 1100).reason,
             RejectReason::MissingAuthentication);
    CHECK_EQ(guard.findNeighbor(keyA())->routeUpdatePacketsAccepted, uint64_t{1});

    // Tampered authenticated route Update fails HMAC and is not counted.
    std::vector<uint8_t> tamperedUpdate = update;
    tamperedUpdate.back() ^= 0x01;
    patchEigrpChecksum(tamperedUpdate);
    CHECK_EQ(guard.handlePacket(tamperedUpdate, srcA(), 1200).reason, RejectReason::BadDigest);
    CHECK_EQ(guard.findNeighbor(keyA())->routeUpdatePacketsAccepted, uint64_t{1});
}

EIGRP_TEST_CASE(hold_timers_are_isolated_per_neighbor_identity) {
    AdjacencyGuard guard = makeGuard();
    const Key key = testKey();
    const IpAddress sourceC = IpAddress::ipv4({10, 0, 0, 3});

    // A uses a 2-second hold; B uses the default 15-second hold.
    CHECK(guard.handlePacket(helloPacket(key, srcA(), 0, defaultK(), 2), srcA(), 0).accepted);
    CHECK(guard.handlePacket(helloPacket(key, sourceC, 0, defaultK(), 15), sourceC, 1000)
              .accepted);

    CHECK_EQ(guard.expireHoldTimers(2000), std::size_t{1});
    CHECK_EQ(guard.findNeighbor(keyA())->state, NeighborState::Down);
    CHECK_EQ(guard.findNeighbor(makeNeighborKey(sourceC, 100, 0))->state, NeighborState::Up);
    CHECK_EQ(guard.expireHoldTimers(15999), std::size_t{0});
    CHECK_EQ(guard.expireHoldTimers(16000), std::size_t{1});
    CHECK_EQ(guard.findNeighbor(makeNeighborKey(sourceC, 100, 0))->state, NeighborState::Down);
}

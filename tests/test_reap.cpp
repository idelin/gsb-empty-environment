#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "shim6/codec.hpp"
#include "shim6/reap.hpp"

using namespace shim6;
using namespace shim6test;

SHIM_TEST(keepalive_validates_tag_and_locator_envelope) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();
    ReapEngine alice_reap(fixture.ownership, fixture.alice_random, fixture.clock);
    ReapEngine bob_reap(fixture.ownership, fixture.bob_random, fixture.clock);

    Result<Bytes> keepalive = alice_reap.buildKeepalive(flow.alice);
    SHIM_CHECK_OK(keepalive);
    PacketEnvelope packet = envelope(kAliceLocator1, kBobLocator1, keepalive.value());
    Status status = bob_reap.handleKeepalive(flow.bob, packet);
    SHIM_CHECK(status.ok());

    Result<ShimMessage> decoded = decodeMessage(keepalive.value());
    SHIM_CHECK_OK(decoded);
    ShimMessage tampered = decoded.take();
    tampered.context_tag = 0x0abcdef123ULL;
    Result<Bytes> bad_wire = encodeMessage(tampered);
    SHIM_CHECK_OK(bad_wire);
    PacketEnvelope bad_packet = envelope(kAliceLocator1, kBobLocator1, bad_wire.take());
    Status bad_status = bob_reap.handleKeepalive(flow.bob, bad_packet);
    SHIM_CHECK(!bad_status.ok());
    SHIM_CHECK_EQ(bad_status.error(), ProtocolError::ContextTagCollision);

    PacketEnvelope unauthorized_envelope =
        envelope(kEvilLocator, kBobLocator1, keepalive.value());
    Status unauthorized = bob_reap.handleKeepalive(flow.bob, unauthorized_envelope);
    SHIM_CHECK_EQ(unauthorized.error(), ProtocolError::UnauthorizedLocator);
}

SHIM_TEST(probe_closed_loop_confirms_new_path_bidirectionally) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();
    ReapEngine alice_reap(fixture.ownership, fixture.alice_random, fixture.clock);
    ReapEngine bob_reap(fixture.ownership, fixture.bob_random, fixture.clock);

    Result<Bytes> probe_result =
        alice_reap.buildProbe(flow.alice, kAliceNewLocator, kBobNewLocator, 0x12345678U);
    SHIM_CHECK_OK(probe_result);
    Bytes alice_probe = probe_result.take();

    Result<ShimMessage> probe_message = decodeMessage(alice_probe);
    SHIM_CHECK_OK(probe_message);
    std::uint32_t alice_nonce = probe_message.value().probe.sent.front().nonce;

    PacketEnvelope alice_to_bob = envelope(kAliceNewLocator, kBobNewLocator, alice_probe);
    Result<ReapReceiveOutcome> bob_first = bob_reap.handleProbe(flow.bob, alice_to_bob);
    SHIM_CHECK_OK(bob_first);
    ReapReceiveOutcome bob_reply = bob_first.take();
    SHIM_CHECK(!bob_reply.path_switch_completed);
    SHIM_CHECK_EQ(bob_reply.state, ReapState::Exploring);
    SHIM_CHECK_EQ(bob_reply.envelope.source, kBobNewLocator);
    SHIM_CHECK_EQ(bob_reply.envelope.destination, kAliceNewLocator);
    SHIM_CHECK(bob_reap.runtime().received.count(alice_nonce) == 1U);

    Result<ReapReceiveOutcome> alice_first = alice_reap.handleProbe(flow.alice, bob_reply.envelope);
    SHIM_CHECK_OK(alice_first);
    ReapReceiveOutcome alice_reply = alice_first.take();
    SHIM_CHECK(alice_reply.path_switch_completed);
    SHIM_CHECK_EQ(alice_reap.runtime().mode, ReapState::Operational);
    SHIM_CHECK_EQ(alice_reap.runtime().active_source, kAliceNewLocator);
    SHIM_CHECK_EQ(alice_reap.runtime().active_destination, kBobNewLocator);
    SHIM_CHECK(alice_reap.runtime().sent.at(alice_nonce).reported_received);

    Result<ReapReceiveOutcome> bob_second = bob_reap.handleProbe(flow.bob, alice_reply.envelope);
    SHIM_CHECK_OK(bob_second);
    ReapReceiveOutcome bob_final = bob_second.take();
    SHIM_CHECK(bob_final.path_switch_completed);
    SHIM_CHECK_EQ(bob_reap.runtime().mode, ReapState::Operational);
    SHIM_CHECK_EQ(bob_reap.runtime().active_source, kBobNewLocator);
    SHIM_CHECK_EQ(bob_reap.runtime().active_destination, kAliceNewLocator);
}

SHIM_TEST(reap_rejects_forged_nonce_reports_and_unauthorized_paths) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();
    ReapEngine alice_reap(fixture.ownership, fixture.alice_random, fixture.clock);
    ReapEngine bob_reap(fixture.ownership, fixture.bob_random, fixture.clock);

    Result<Bytes> evil_probe =
        alice_reap.buildProbe(flow.alice, kEvilLocator, kBobNewLocator);
    SHIM_CHECK_ERROR(evil_probe, ProtocolError::UnauthorizedLocator);

    ProbeEntry current{kAliceNewLocator, kBobNewLocator, 0x11111111U, 0U};
    ProbeEntry bogus_report{kBobNewLocator, kAliceNewLocator, 0xdeadbeefU, 0U};
    ProbeContent content;
    content.probes_sent = 1;
    content.probes_received = 1;
    content.state = ReapState::Exploring;
    content.sent.push_back(current);
    content.received.push_back(bogus_report);

    ShimMessage forged;
    forged.type = MessageType::Probe;
    forged.context_tag = flow.bob.local_tag;
    forged.has_probe = true;
    forged.probe = content;
    Result<Bytes> forged_wire = encodeMessage(forged);
    SHIM_CHECK_OK(forged_wire);

    PacketEnvelope forged_envelope =
        envelope(kAliceNewLocator, kBobNewLocator, forged_wire.take());
    Result<ReapReceiveOutcome> forged_result = bob_reap.handleProbe(flow.bob, forged_envelope);
    SHIM_CHECK_ERROR(forged_result, ProtocolError::ProbeNonceMismatch);

    Result<Bytes> valid_probe =
        alice_reap.buildProbe(flow.alice, kAliceNewLocator, kBobNewLocator);
    SHIM_CHECK_OK(valid_probe);
    PacketEnvelope wrong_outer = envelope(kEvilLocator, kBobNewLocator, valid_probe.take());
    Result<ReapReceiveOutcome> outer_mismatch = bob_reap.handleProbe(flow.bob, wrong_outer);
    SHIM_CHECK_ERROR(outer_mismatch, ProtocolError::PathSwitchRejected);

    Context closed = flow.alice;
    closed.phase = ContextPhase::Closed;
    Result<Bytes> closed_keepalive = alice_reap.buildKeepalive(closed);
    SHIM_CHECK_ERROR(closed_keepalive, ProtocolError::StateViolation);
}

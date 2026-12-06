#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "shim6/codec.hpp"
#include "shim6/update.hpp"

using namespace shim6;
using namespace shim6test;

SHIM_TEST(locator_update_closed_loop_advances_generation) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();
    LocatorUpdateEngine alice_update(fixture.ownership, fixture.alice_random, fixture.clock);
    LocatorUpdateEngine bob_update(fixture.ownership, fixture.bob_random, fixture.clock);

    LocatorListOption new_alice_locators{8U, {kAliceLocator2, kAliceNewLocator}};
    Result<Bytes> request = alice_update.buildUpdateRequest(flow.alice, new_alice_locators);
    SHIM_CHECK_OK(request);
    SHIM_CHECK_EQ(alice_update.outstandingCount(), 1U);

    PacketEnvelope request_envelope =
        envelope(kAliceLocator2, kBobLocator1, request.take());
    Result<UpdateReceiveOutcome> received =
        bob_update.handleUpdateRequest(flow.bob, request_envelope);
    SHIM_CHECK_OK(received);
    UpdateReceiveOutcome outcome = received.take();
    SHIM_CHECK_EQ(outcome.generation, 8U);
    SHIM_CHECK_EQ(flow.bob.peer_locators.generation, 8U);
    SHIM_CHECK(addressInLocatorList(kAliceNewLocator, flow.bob.peer_locators));

    Status ack_status = alice_update.handleUpdateAcknowledgement(flow.alice, outcome.envelope);
    SHIM_CHECK(ack_status.ok());
    SHIM_CHECK_EQ(alice_update.outstandingCount(), 0U);
}

SHIM_TEST(update_engine_rejects_generation_rollback_bad_tag_and_unknown_ack) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();
    LocatorUpdateEngine alice_update(fixture.ownership, fixture.alice_random, fixture.clock);
    LocatorUpdateEngine bob_update(fixture.ownership, fixture.bob_random, fixture.clock);

    LocatorListOption rolled_back{6U, {kAliceLocator1}};
    Result<Bytes> local_rollback = alice_update.buildUpdateRequest(flow.alice, rolled_back);
    SHIM_CHECK_ERROR(local_rollback, ProtocolError::GenerationRollback);

    ShimMessage old_request;
    old_request.type = MessageType::UpdateRequest;
    old_request.context_tag = flow.bob.local_tag;
    old_request.request_nonce = 0xabcdef01U;
    old_request.options.push_back(Option{
        static_cast<std::uint8_t>(OptionType::LocatorList),
        encodeLocatorListData(LocatorListOption{1U, {kAliceLocator1}})});
    Result<Bytes> old_wire = encodeMessage(old_request);
    SHIM_CHECK_OK(old_wire);
    PacketEnvelope old_envelope = envelope(kAliceLocator1, kBobLocator1, old_wire.take());
    Result<UpdateReceiveOutcome> rollback_result =
        bob_update.handleUpdateRequest(flow.bob, old_envelope);
    SHIM_CHECK_ERROR(rollback_result, ProtocolError::GenerationRollback);
    SHIM_CHECK_EQ(flow.bob.peer_locators.generation, fixture.alice_locators.generation);

    ShimMessage wrong_tag_request = old_request;
    wrong_tag_request.context_tag = 0x0123456789ULL;
    Result<Bytes> wrong_tag_wire = encodeMessage(wrong_tag_request);
    SHIM_CHECK_OK(wrong_tag_wire);
    PacketEnvelope wrong_tag_envelope =
        envelope(kAliceLocator1, kBobLocator1, wrong_tag_wire.take());
    Result<UpdateReceiveOutcome> tag_result =
        bob_update.handleUpdateRequest(flow.bob, wrong_tag_envelope);
    SHIM_CHECK_ERROR(tag_result, ProtocolError::ContextTagCollision);

    ShimMessage unknown_ack;
    unknown_ack.type = MessageType::UpdateAcknowledgement;
    unknown_ack.context_tag = flow.alice.local_tag;
    unknown_ack.request_nonce = 0xdeadbeefU;
    Result<Bytes> ack_wire = encodeMessage(unknown_ack);
    SHIM_CHECK_OK(ack_wire);
    PacketEnvelope ack_envelope = envelope(kBobUlid, kAliceUlid, ack_wire.take());
    Status ack_status = alice_update.handleUpdateAcknowledgement(flow.alice, ack_envelope);
    SHIM_CHECK(!ack_status.ok());
    SHIM_CHECK_EQ(ack_status.error(), ProtocolError::NonceMismatch);
}

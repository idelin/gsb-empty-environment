#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "shim6/codec.hpp"

using namespace shim6;
using namespace shim6test;

SHIM_TEST(four_step_handshake_binds_ulids_tags_and_nonces) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();

    SHIM_CHECK_EQ(flow.alice.phase, ContextPhase::Established);
    SHIM_CHECK_EQ(flow.bob.phase, ContextPhase::Established);
    SHIM_CHECK_EQ(fixture.responder.contexts().size(), 1U);
    SHIM_CHECK_EQ(fixture.responder.i1Count(), 1U);

    Result<ShimMessage> i1_result = decodeMessage(flow.i1.shim);
    SHIM_CHECK_OK(i1_result);
    ShimMessage i1 = i1_result.take();
    SHIM_CHECK_EQ(i1.type, MessageType::I1);
    SHIM_CHECK_EQ(i1.context_tag, flow.alice.local_tag);
    SHIM_CHECK_EQ(i1.initiator_nonce, flow.alice.initiator_nonce);
    SHIM_CHECK(i1.has_ulid_pair);
    SHIM_CHECK_EQ(i1.ulid_pair.initiator, kAliceUlid);
    SHIM_CHECK_EQ(i1.ulid_pair.responder, kBobUlid);
    SHIM_CHECK(findOption(i1, OptionType::ResponderValidator) == nullptr);
    SHIM_CHECK(findOption(i1, OptionType::LocatorList) != nullptr);

    Result<ShimMessage> r1_result = decodeMessage(flow.r1.shim);
    SHIM_CHECK_OK(r1_result);
    ShimMessage r1 = r1_result.take();
    SHIM_CHECK_EQ(r1.type, MessageType::R1);
    SHIM_CHECK_EQ(r1.context_tag, flow.bob.local_tag);
    SHIM_CHECK_EQ(r1.initiator_nonce, flow.alice.initiator_nonce);
    SHIM_CHECK_EQ(r1.responder_nonce, flow.bob.responder_nonce);
    SHIM_CHECK(findOption(r1, OptionType::ResponderValidator) != nullptr);
    SHIM_CHECK(findOption(r1, OptionType::LocatorList) != nullptr);

    Result<ShimMessage> i2_result = decodeMessage(flow.i2.i2);
    SHIM_CHECK_OK(i2_result);
    ShimMessage i2 = i2_result.take();
    SHIM_CHECK_EQ(i2.type, MessageType::I2);
    SHIM_CHECK_EQ(i2.context_tag, flow.alice.local_tag);
    SHIM_CHECK_EQ(i2.initiator_nonce, flow.alice.initiator_nonce);
    SHIM_CHECK_EQ(i2.responder_nonce, flow.bob.responder_nonce);
    const Option* i2_validator = findOption(i2, OptionType::ResponderValidator);
    const Option* r1_validator = findOption(r1, OptionType::ResponderValidator);
    SHIM_CHECK(i2_validator != nullptr && r1_validator != nullptr);
    SHIM_CHECK_EQ(i2_validator->data, r1_validator->data);

    Result<ShimMessage> r2_result = decodeMessage(flow.r2.r2);
    SHIM_CHECK_OK(r2_result);
    ShimMessage r2 = r2_result.take();
    SHIM_CHECK_EQ(r2.type, MessageType::R2);
    SHIM_CHECK_EQ(r2.context_tag, flow.bob.local_tag);
    SHIM_CHECK_EQ(r2.initiator_nonce, flow.alice.initiator_nonce);
    SHIM_CHECK_EQ(r2.responder_nonce, flow.bob.responder_nonce);
    SHIM_CHECK(findOption(r2, OptionType::ResponderValidator) == nullptr);
    SHIM_CHECK(findOption(r2, OptionType::LocatorList) != nullptr);

    SHIM_CHECK_EQ(flow.alice.local_tag, flow.bob.peer_tag);
    SHIM_CHECK_EQ(flow.alice.peer_tag, flow.bob.local_tag);
    SHIM_CHECK_EQ(flow.alice.local_ulid, kAliceUlid);
    SHIM_CHECK_EQ(flow.alice.peer_ulid, kBobUlid);
    SHIM_CHECK_EQ(flow.bob.local_ulid, kBobUlid);
    SHIM_CHECK_EQ(flow.bob.peer_ulid, kAliceUlid);
    SHIM_CHECK_EQ(flow.alice.peer_locators.generation, fixture.bob_locators.generation);
    SHIM_CHECK_EQ(flow.bob.peer_locators.generation, fixture.alice_locators.generation);
}

SHIM_TEST(validator_authority_accepts_active_and_rotated_keys_with_window) {
    FixedClock clock{5'000};
    ValidatorAuthority authority(testKey(), 10U, clock, ValidatorPolicy{60, 2, 16});

    ValidatorClaims claims;
    claims.initiator_ulid = kAliceUlid;
    claims.responder_ulid = kBobUlid;
    claims.initiator_tag = 100U;
    claims.responder_tag = 200U;
    claims.initiator_nonce = 11U;
    claims.responder_nonce = 22U;

    ValidatorToken token = authority.issue(claims);
    SHIM_CHECK(authority.authenticate(token).ok());

    authority.rotate(fromHex("ffeeddccbbaa99887766554433221100"), 11U, 120U);
    SHIM_CHECK(authority.authenticate(token).ok());

    clock.advance(61);
    SHIM_CHECK_ERROR(authority.authenticate(token), ProtocolError::ValidatorExpired);

    ValidatorToken fresh = authority.issue(claims);
    SHIM_CHECK(fresh.key_id == 11U);
    SHIM_CHECK(authority.authenticate(fresh).ok());
}

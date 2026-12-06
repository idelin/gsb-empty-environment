#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "shim6/codec.hpp"

using namespace shim6;
using namespace shim6test;

SHIM_TEST(i1_flood_never_allocates_responder_context) {
    FullHandshakeFixture fixture;
    constexpr int kFloodCount = 300;

    for (int i = 0; i < kFloodCount; ++i) {
        Result<HandshakePacket> i1 =
            fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
        SHIM_CHECK_OK(i1);

        Result<HandshakePacket> r1 = fixture.responder.handleI1(i1.value().envelope);
        SHIM_CHECK_OK(r1);

        Result<ShimMessage> r1_message = decodeMessage(r1.value().shim);
        SHIM_CHECK_OK(r1_message);
        SHIM_CHECK_EQ(r1_message.value().type, MessageType::R1);
        SHIM_CHECK(findOption(r1_message.value(), OptionType::ResponderValidator) != nullptr);
    }

    SHIM_CHECK_EQ(fixture.responder.i1Count(), static_cast<std::uint64_t>(kFloodCount));
    SHIM_CHECK_EQ(fixture.responder.contexts().size(), 0U);
    SHIM_CHECK_EQ(fixture.authority.replayCacheSize(), 0U);

    Result<HandshakePacket> valid_i1 =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(valid_i1);
    Bytes bad_checksum = valid_i1.value().shim;
    bad_checksum[10] ^= 0x80U;
    PacketEnvelope bad_envelope =
        envelope(kAliceUlid, kBobUlid, bad_checksum);
    SHIM_CHECK_ERROR(fixture.responder.handleI1(bad_envelope), ProtocolError::BadChecksum);
    SHIM_CHECK_EQ(fixture.responder.i1Count(), static_cast<std::uint64_t>(kFloodCount));
}

SHIM_TEST(expired_validator_is_rejected_after_time_window) {
    FullHandshakeFixture fixture;

    Result<HandshakePacket> i1 =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(i1);
    Result<HandshakePacket> r1 = fixture.responder.handleI1(i1.value().envelope);
    SHIM_CHECK_OK(r1);
    Result<R1Acceptance> i2 = fixture.initiator.acceptR1(r1.value().envelope);
    SHIM_CHECK_OK(i2);

    fixture.clock.advance(fixture.policy.lifetime_seconds + 1);
    SHIM_CHECK_ERROR(fixture.responder.handleI2(i2.value().envelope),
                     ProtocolError::ValidatorExpired);
    SHIM_CHECK_EQ(fixture.responder.contexts().size(), 0U);
}

SHIM_TEST(same_validator_cannot_be_replayed_for_second_i2) {
    FullHandshakeFixture fixture;
    FullHandshakeFixture::Flow flow = fixture.runFullHandshake();
    SHIM_CHECK_EQ(fixture.responder.contexts().size(), 1U);

    Result<I2Acceptance> replay = fixture.responder.handleI2(flow.i2.envelope);
    SHIM_CHECK_ERROR(replay, ProtocolError::ValidatorReplay);
    SHIM_CHECK_EQ(fixture.responder.contexts().size(), 1U);
}

SHIM_TEST(validator_from_one_session_cannot_bind_another_session) {
    FullHandshakeFixture fixture;

    Result<HandshakePacket> i1a =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(i1a);
    Result<HandshakePacket> r1a = fixture.responder.handleI1(i1a.value().envelope);
    SHIM_CHECK_OK(r1a);
    Result<R1Acceptance> i2a = fixture.initiator.acceptR1(r1a.value().envelope);
    SHIM_CHECK_OK(i2a);

    Result<HandshakePacket> i1b =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(i1b);
    Result<HandshakePacket> r1b = fixture.responder.handleI1(i1b.value().envelope);
    SHIM_CHECK_OK(r1b);
    Result<R1Acceptance> i2b = fixture.initiator.acceptR1(r1b.value().envelope);
    SHIM_CHECK_OK(i2b);

    Result<ShimMessage> i2a_message = decodeMessage(i2a.value().i2);
    Result<ShimMessage> i2b_message = decodeMessage(i2b.value().i2);
    SHIM_CHECK_OK(i2a_message);
    SHIM_CHECK_OK(i2b_message);

    const Option* validator_a = findOption(i2a_message.value(), OptionType::ResponderValidator);
    Option* validator_b = findOption(i2b_message.value(), OptionType::ResponderValidator);
    SHIM_CHECK(validator_a != nullptr && validator_b != nullptr);
    validator_b->data = validator_a->data;

    Result<Bytes> cross_wire = encodeMessage(i2b_message.value());
    SHIM_CHECK_OK(cross_wire);
    PacketEnvelope cross_envelope = i2b.value().envelope;
    cross_envelope.shim = cross_wire.take();

    SHIM_CHECK_ERROR(fixture.responder.handleI2(cross_envelope),
                    ProtocolError::ValidatorMismatch);
    SHIM_CHECK_EQ(fixture.responder.contexts().size(), 0U);
}

SHIM_TEST(unauthorized_locator_in_i1_i2_and_r1_is_blocked) {
    FullHandshakeFixture fixture;

    LocatorListOption evil_i1_list{1U, {kAliceLocator1, kEvilLocator}};
    Result<HandshakePacket> evil_i1 =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, evil_i1_list);
    SHIM_CHECK_OK(evil_i1);
    SHIM_CHECK_ERROR(fixture.responder.handleI1(evil_i1.value().envelope),
                     ProtocolError::UnauthorizedLocator);

    Result<HandshakePacket> good_i1 =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(good_i1);
    Result<HandshakePacket> r1 = fixture.responder.handleI1(good_i1.value().envelope);
    SHIM_CHECK_OK(r1);
    Result<R1Acceptance> i2 = fixture.initiator.acceptR1(r1.value().envelope);
    SHIM_CHECK_OK(i2);

    Result<ShimMessage> i2_message = decodeMessage(i2.value().i2);
    SHIM_CHECK_OK(i2_message);
    Option* locator_option = findOption(i2_message.value(), OptionType::LocatorList);
    SHIM_CHECK(locator_option != nullptr);
    locator_option->data =
        encodeLocatorListData(LocatorListOption{1U, {kAliceLocator1, kEvilLocator}});
    Result<Bytes> evil_i2_wire = encodeMessage(i2_message.value());
    SHIM_CHECK_OK(evil_i2_wire);

    PacketEnvelope evil_i2_envelope = i2.value().envelope;
    evil_i2_envelope.shim = evil_i2_wire.take();
    SHIM_CHECK_ERROR(fixture.responder.handleI2(evil_i2_envelope),
                     ProtocolError::UnauthorizedLocator);

    FixedClock clock{12345};
    FixedRandom initiator_random{0x5555U};
    FixedRandom responder_random{0x6666U};
    ValidatorAuthority authority(testKey(), 3U, clock);
    LocatorOwnershipCallback ownership =
        allowPrefixes({"2001:db8:a::/48", "2001:db8:b::/48"});
    LocatorListOption evil_r1_list{1U, {kBobLocator1, kEvilLocator}};
    HandshakeResponder evil_r1_responder(
        authority, clock, ownership,
        [&](const Ipv6Address&) { return evil_r1_list; }, responder_random);
    HandshakeInitiator evil_r1_initiator(initiator_random, clock, ownership);

    Result<HandshakePacket> local_i1 =
        evil_r1_initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(local_i1);
    Result<HandshakePacket> evil_r1 = evil_r1_responder.handleI1(local_i1.value().envelope);
    SHIM_CHECK_OK(evil_r1);
    SHIM_CHECK_ERROR(evil_r1_initiator.acceptR1(evil_r1.value().envelope),
                     ProtocolError::UnauthorizedLocator);
}

SHIM_TEST(generation_number_rollback_in_r2_is_rejected) {
    FullHandshakeFixture fixture;

    Result<HandshakePacket> i1 =
        fixture.initiator.createI1(kAliceUlid, kBobUlid, fixture.alice_locators);
    SHIM_CHECK_OK(i1);
    Result<HandshakePacket> r1 = fixture.responder.handleI1(i1.value().envelope);
    SHIM_CHECK_OK(r1);
    Result<R1Acceptance> i2 = fixture.initiator.acceptR1(r1.value().envelope);
    SHIM_CHECK_OK(i2);

    Result<ShimMessage> r1_message = decodeMessage(r1.value().shim);
    SHIM_CHECK_OK(r1_message);
    ShimMessage old_r2;
    old_r2.type = MessageType::R2;
    old_r2.context_tag = r1_message.value().context_tag;
    old_r2.initiator_nonce = r1_message.value().initiator_nonce;
    old_r2.responder_nonce = r1_message.value().responder_nonce;
    UlidPair pair{kAliceUlid, kBobUlid};
    old_r2.options.push_back(
        Option{static_cast<std::uint8_t>(OptionType::UlidPair), encodeUlidPairData(pair)});
    LocatorListOption rolled_back{1U, {kBobLocator1, kBobLocator2}};
    old_r2.options.push_back(
        Option{static_cast<std::uint8_t>(OptionType::LocatorList),
               encodeLocatorListData(rolled_back)});

    Result<Bytes> old_r2_wire = encodeMessage(old_r2);
    SHIM_CHECK_OK(old_r2_wire);
    PacketEnvelope old_r2_envelope =
        envelope(kBobUlid, kAliceUlid, old_r2_wire.take());
    SHIM_CHECK_ERROR(fixture.initiator.acceptR2(old_r2_envelope),
                     ProtocolError::GenerationRollback);
}

SHIM_TEST(context_table_capacity_blocks_third_established_context) {
    FixedClock clock{9000ULL};
    FixedRandom alice_random{0x33333333U};
    FixedRandom bob_random{0x44444444U};
    ValidatorAuthority authority(testKey(), 7U, clock, ValidatorPolicy{120, 5, 64});
    LocatorOwnershipCallback ownership =
        allowPrefixes({"2001:db8:a::/48", "2001:db8:b::/48"});
    LocatorListOption alice_list{3U, {kAliceLocator1, kAliceLocator2}};
    LocatorListOption bob_list{4U, {kBobLocator1, kBobLocator2}};

    HandshakeInitiator initiator(alice_random, clock, ownership);
    HandshakeResponder responder(
        authority, clock, ownership,
        [&](const Ipv6Address& claimed) {
            return claimed == kBobUlid ? bob_list : LocatorListOption{};
        },
        bob_random, 2);

    for (int session = 0; session < 3; ++session) {
        Result<HandshakePacket> i1 =
            initiator.createI1(kAliceUlid, kBobUlid, alice_list);
        SHIM_CHECK_OK(i1);
        Result<HandshakePacket> r1 = responder.handleI1(i1.value().envelope);
        SHIM_CHECK_OK(r1);
        Result<R1Acceptance> i2 = initiator.acceptR1(r1.value().envelope);
        SHIM_CHECK_OK(i2);
        Result<I2Acceptance> r2 = responder.handleI2(i2.value().envelope);
        if (session < 2) {
            SHIM_CHECK_OK(r2);
        } else {
            SHIM_CHECK_ERROR(r2, ProtocolError::TableCapacityExceeded);
        }
    }

    SHIM_CHECK_EQ(responder.contexts().size(), 2U);
    SHIM_CHECK_EQ(responder.i1Count(), 3U);
}

SHIM_TEST(context_table_detects_tag_collision) {
    ContextTable table(2);
    Context first;
    first.local_tag = 0x123456789ULL;
    first.local_ulid = kBobUlid;
    first.peer_ulid = kAliceUlid;
    SHIM_CHECK(table.insert(first).ok());

    Context duplicate = first;
    duplicate.peer_tag = 0x999ULL;
    Status status = table.insert(duplicate);
    SHIM_CHECK(!status.ok());
    SHIM_CHECK_EQ(status.error(), ProtocolError::ContextTagCollision);
    SHIM_CHECK_EQ(table.size(), 1U);
}

SHIM_TEST(tampered_validator_mac_is_rejected) {
    FixedClock clock{777ULL};
    ValidatorAuthority authority(testKey(), 9U, clock);
    ValidatorClaims claims;
    claims.initiator_ulid = kAliceUlid;
    claims.responder_ulid = kBobUlid;
    claims.initiator_tag = 123U;
    claims.responder_tag = 456U;
    claims.initiator_nonce = 7U;
    claims.responder_nonce = 8U;
    ValidatorToken token = authority.issue(claims);
    token.mac[0] ^= 0x01U;
    Status status = authority.authenticate(token);
    SHIM_CHECK(!status.ok());
    SHIM_CHECK_EQ(status.error(), ProtocolError::ValidatorMismatch);
}

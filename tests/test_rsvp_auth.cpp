#include "rsvp_auth.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using rsvp::auth::AuthError;
using rsvp::auth::Bytes;
using rsvp::auth::BuildResult;
using rsvp::auth::ChallengeTicket;
using rsvp::auth::IntegrityObject;
using rsvp::auth::KeyIdentifier;
using rsvp::auth::KeyMaterial;
using rsvp::auth::MessageCodec;
using rsvp::auth::MessageType;
using rsvp::auth::ResponseTicket;
using rsvp::auth::RsvpObject;
using rsvp::auth::SequenceNumber;
using rsvp::auth::SessionConfig;
using rsvp::auth::SessionManager;
using rsvp::auth::VerifyResult;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

Bytes bytesFromHex(const std::string& hex) {
    Bytes result;
    result.reserve(hex.size() / 2U);
    for (std::size_t i = 0; i + 1U < hex.size(); i += 2U) {
        const int high = std::stoi(hex.substr(i, 1), nullptr, 16);
        const int low = std::stoi(hex.substr(i + 1U, 1), nullptr, 16);
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

Bytes secretBytes() {
    return Bytes{0x10, 0x32, 0x54, 0x76, 0x98, 0xba,
                 0xdc, 0xfe, 0x01, 0x23, 0x45, 0x67,
                 0x89, 0xab, 0xcd, 0xef};
}

KeyMaterial keyMaterial(KeyIdentifier id = 0x123456789abcULL,
                        std::uint64_t valid_from = 0,
                        std::uint64_t valid_until = UINT64_MAX) {
    KeyMaterial key;
    key.key_id = id;
    key.secret = secretBytes();
    key.valid_from_ms = valid_from;
    key.valid_until_ms = valid_until;
    key.can_send = true;
    return key;
}

SessionConfig defaultConfig() {
    SessionConfig config;
    config.challenge_timeout_ms = 1000;
    config.initial_restart_epoch = 1;
    config.initial_message_counter = 0;
    config.require_authentication = true;
    config.challenge_on_restart_epoch_change = true;
    config.auto_issue_challenges = true;
    config.replay_window = 64;
    return config;
}

void installPeerKeys(SessionManager& a, SessionManager& b,
                     KeyIdentifier key_id = 0x123456789abcULL) {
    CHECK(a.addKey("peer-b", keyMaterial(key_id), 0));
    CHECK(b.addKey("peer-a", keyMaterial(key_id), 0));
}

Bytes signStandaloneMessage(MessageType type, const Bytes& key,
                            KeyIdentifier key_id,
                            const SequenceNumber& sequence,
                            const std::vector<RsvpObject>& objects = {}) {
    Bytes message;
    AuthError error = AuthError::None;
    CHECK(MessageCodec::encode(type, objects, message, error));
    IntegrityObject integrity;
    integrity.flags = 0x01;
    integrity.key_id = key_id;
    integrity.sequence = sequence;
    CHECK(MessageCodec::appendAndSign(message, integrity, key, error));
    return message;
}

void testHmacSha256() {
    const Bytes abc{'a', 'b', 'c'};
    const Bytes expected_sha = bytesFromHex(
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad");
    const auto actual_sha =
        rsvp::auth::sha256Digest(abc.data(), abc.size());
    CHECK(std::memcmp(actual_sha.data(), expected_sha.data(), 32U) == 0);

    const Bytes key1 = bytesFromHex(
        "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    const Bytes data1 = bytesFromHex("4869205468657265");
    const Bytes expected1 = bytesFromHex(
        "b0344c61d8db38535ca8afceaf0bf12b"
        "881dc200c9833da726e9376c2e32cff7");
    const auto actual1 = rsvp::auth::hmacSha256(key1, data1);
    CHECK(std::memcmp(actual1.data(), expected1.data(), expected1.size()) ==
          0);

    const Bytes key2 = Bytes{'J', 'e', 'f', 'e'};
    const Bytes data2 = Bytes{'w', 'h', 'a', 't', ' ', 'd', 'o', ' ',
                              'y', 'a', ' ', 'w', 'a', 'n', 't', ' ',
                              'f', 'o', 'r', ' ', 'n', 'o', 't', 'h',
                              'i', 'n', 'g', '?'};
    const Bytes expected2 = bytesFromHex(
        "5bdcc146bf60754e6a042426089575c7"
        "5a003f089d2739839dec58b964ec3843");
    const auto actual2 = rsvp::auth::hmacSha256(key2, data2);
    CHECK(std::memcmp(actual2.data(), expected2.data(), expected2.size()) ==
          0);

    const Bytes key3 = bytesFromHex(
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    const Bytes data3 = bytesFromHex(
        "dddddddddddddddddddddddddddddddddddddddddddddddddd"
        "dddddddddddddddddddddddddddddddddddddddddddddddddd");
    const Bytes expected3 = bytesFromHex(
        "773ea91e36800e46854db8ebd09181a7"
        "2959098b3ef8c122d9635514ced565fe");
    const auto actual3 = rsvp::auth::hmacSha256(key3, data3);
    CHECK(std::memcmp(actual3.data(), expected3.data(), expected3.size()) ==
          0);

    Bytes key4(131U, 0xaaU);
    const Bytes data4 = Bytes{'T', 'e', 's', 't', ' ', 'U', 's', 'i',
                              'n', 'g', ' ', 'L', 'a', 'r', 'g', 'e',
                              'r', ' ', 'T', 'h', 'a', 'n', ' ', 'B',
                              'l', 'o', 'c', 'k', '-', 'S', 'i', 'z',
                              'e', ' ', 'K', 'e', 'y', ' ', '-', ' ',
                              'H', 'a', 's', 'h', ' ', 'K', 'e', 'y',
                              ' ', 'F', 'i', 'r', 's', 't'};
    const Bytes expected4 = bytesFromHex(
        "60e431591ee0b67f0d8a26aacbf5b77f"
        "8e0bc6213728c5140546040f0ee37f54");
    const auto actual4 = rsvp::auth::hmacSha256(key4, data4);
    CHECK(std::memcmp(actual4.data(), expected4.data(), expected4.size()) ==
          0);
}

void testZeroedDigestAndCodec() {
    const Bytes key = secretBytes();
    const KeyIdentifier key_id = 0x123456789abcULL;
    Bytes message = signStandaloneMessage(
        MessageType::Path, key, key_id, SequenceNumber::fromParts(7, 9));

    CHECK(message.size() == 8U + rsvp::auth::kIntegrityObjectSize);
    CHECK(message[6] == 0U && message[7] == 60U);

    Bytes expected_input = message;
    std::memset(expected_input.data() + expected_input.size() - 32U, 0, 32U);
    const auto expected =
        rsvp::auth::hmacSha256(key.data(), key.size(), expected_input.data(),
                               expected_input.size());
    CHECK(std::memcmp(expected.data(),
                      message.data() + message.size() - 32U, 32U) == 0);

    rsvp::auth::DecodedMessage decoded;
    AuthError error = AuthError::None;
    CHECK(MessageCodec::decode(message, decoded, error));
    CHECK(decoded.integrity.size() == 1U);
    CHECK(decoded.integrity[0].object.key_id == key_id);
    CHECK(decoded.integrity[0].object.sequence ==
          SequenceNumber::fromParts(7, 9));
    CHECK(decoded.integrity[0].object.digest[0] != 0U);

    Bytes modified = message;
    modified[modified.size() - 1U] ^= 0x01U;
    CHECK(!MessageCodec::verifyIntegrity(modified, decoded.integrity[0], key,
                                         error));
    CHECK(error == AuthError::DigestMismatch);

    Bytes duplicate = message;
    duplicate.insert(duplicate.end(), message.end() - 52, message.end());
    duplicate[6] = 0U;
    duplicate[7] = 112U;
    rsvp::auth::DecodedMessage duplicate_decoded;
    CHECK(!MessageCodec::decode(duplicate, duplicate_decoded, error));
    CHECK(error == AuthError::DuplicateIntegrity);
}

void testHandshakeResynchronization() {
    SessionConfig config = defaultConfig();
    SessionManager a(config);
    SessionManager b(config);
    installPeerKeys(a, b);

    BuildResult first =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 0);
    CHECK(first.ok);
    CHECK(first.sequence == SequenceNumber::fromParts(1, 0));
    VerifyResult first_receive =
        b.process("peer-a", first.message, 0);
    CHECK(first_receive.accepted);
    CHECK(first_receive.authenticated);

    AuthError restart_error = AuthError::None;
    auto restart_challenges = a.restart(50, &restart_error);
    CHECK(restart_error == AuthError::None);
    CHECK(!restart_challenges.empty());

    BuildResult after_restart =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 50);
    CHECK(after_restart.ok);
    CHECK(after_restart.sequence == SequenceNumber::fromParts(2, 0));

    VerifyResult needs_handshake =
        b.process("peer-a", after_restart.message, 50);
    CHECK(!needs_handshake.accepted);
    CHECK(needs_handshake.error == AuthError::HandshakeRequired);
    CHECK(needs_handshake.challenge_to_send.has_value());

    VerifyResult challenge_received =
        a.process("peer-b", *needs_handshake.challenge_to_send, 50);
    CHECK(challenge_received.accepted);
    CHECK(challenge_received.handshake);
    CHECK(challenge_received.response_to_send.has_value());
    rsvp::auth::DecodedMessage response_decoded;
    AuthError response_decode_error = AuthError::None;
    CHECK(MessageCodec::decode(*challenge_received.response_to_send,
                               response_decoded, response_decode_error));
    CHECK(response_decoded.integrity[0].object_offset == 8U);
    CHECK(response_decoded.challenge[0].object_offset == 60U);

    VerifyResult synced = b.process(
        "peer-a", *challenge_received.response_to_send, 51);
    CHECK(synced.accepted);
    CHECK(synced.handshake);
    CHECK(synced.sequence == SequenceNumber::fromParts(2, 1));

    BuildResult next =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 52);
    CHECK(next.ok);
    CHECK(next.sequence == SequenceNumber::fromParts(2, 2));
    CHECK(b.process("peer-a", next.message, 52).accepted);

    VerifyResult replay_after_sync =
        b.process("peer-a", after_restart.message, 53);
    CHECK(!replay_after_sync.accepted);
    CHECK(replay_after_sync.error == AuthError::Replay);
}

void testReceiverRestartChallenge() {
    SessionConfig config = defaultConfig();
    SessionManager a(config);
    SessionManager b(config);
    installPeerKeys(a, b);

    BuildResult first =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 0);
    CHECK(first.ok);
    CHECK(b.process("peer-a", first.message, 0).accepted);

    AuthError restart_error = AuthError::None;
    auto tickets = b.restart(10, &restart_error);
    CHECK(restart_error == AuthError::None);
    CHECK(!tickets.empty());
    VerifyResult response =
        a.process("peer-b", tickets.front().message, 10);
    CHECK(response.accepted);
    CHECK(response.response_to_send.has_value());
    CHECK(b.process("peer-a", *response.response_to_send, 11).accepted);

    BuildResult second =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 12);
    CHECK(second.ok);
    CHECK(second.sequence == SequenceNumber::fromParts(1, 2));
    CHECK(b.process("peer-a", second.message, 12).accepted);
}

void testChallengeExpiryAndCookieReplay() {
    SessionConfig config = defaultConfig();
    config.challenge_timeout_ms = 10;
    SessionManager a(config);
    SessionManager b(config);
    installPeerKeys(a, b);

    auto ticket = b.issueChallenge("peer-a", 0x123456789abcULL, 0);
    CHECK(ticket.has_value());
    VerifyResult challenge_response =
        a.process("peer-b", ticket->message, 20);
    CHECK(challenge_response.accepted);
    CHECK(challenge_response.response_to_send.has_value());

    VerifyResult expired = b.process(
        "peer-a", *challenge_response.response_to_send, 20);
    CHECK(!expired.accepted);
    CHECK(expired.error == AuthError::ChallengeExpired);

    auto fresh_ticket = b.issueChallenge("peer-a", 0x123456789abcULL, 100);
    CHECK(fresh_ticket.has_value());
    VerifyResult fresh_challenge =
        a.process("peer-b", fresh_ticket->message, 100);
    CHECK(fresh_challenge.accepted);
    CHECK(fresh_challenge.response_to_send.has_value());
    VerifyResult accepted = b.process(
        "peer-a", *fresh_challenge.response_to_send, 100);
    CHECK(accepted.accepted);
    CHECK(accepted.handshake);

    VerifyResult reflected = b.process(
        "peer-a", *fresh_challenge.response_to_send, 101);
    CHECK(!reflected.accepted);
    CHECK(reflected.error == AuthError::ChallengeReplayed);

    rsvp::auth::ChallengeObject fake;
    fake.key_id = 0x123456789abcULL;
    fake.cookie = 0xdeadbeefU;
    const Bytes fake_object = MessageCodec::makeChallengeObject(fake);
    RsvpObject fake_raw;
    fake_raw.class_num = 64;
    fake_raw.c_type = 1;
    fake_raw.value.assign(fake_object.begin() + 4, fake_object.end());
    Bytes forged_base;
    CHECK(MessageCodec::encode(MessageType::IntegrityResponse, {fake_raw},
                               forged_base, expired.error));
    IntegrityObject integrity;
    integrity.flags = 1U;
    integrity.key_id = fake.key_id;
    integrity.sequence = SequenceNumber::fromParts(9, 10);
    CHECK(MessageCodec::appendAndSign(forged_base, integrity, secretBytes(),
                                      expired.error));
    VerifyResult unknown_cookie = b.process("peer-a", forged_base, 101);
    CHECK(!unknown_cookie.accepted);
    CHECK(unknown_cookie.error == AuthError::ChallengeUnknown);

}

void testKeyRotationOverlap() {
    SessionConfig config = defaultConfig();
    SessionManager a(config);
    SessionManager b(config);
    const KeyIdentifier key1 = 0x111111111111ULL;
    const KeyIdentifier key2 = 0x222222222222ULL;
    CHECK(a.addKey("peer-b", keyMaterial(key1), 0));
    CHECK(b.addKey("peer-a", keyMaterial(key1), 0));

    BuildResult old_zero =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 0);
    BuildResult old_one =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 0);
    BuildResult old_two =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 0);
    CHECK(old_zero.ok && old_one.ok && old_two.ok);
    CHECK(b.process("peer-a", old_zero.message, 0).accepted);

    CHECK(a.rotateKey("peer-b", keyMaterial(key2), 100, 50));
    CHECK(b.rotateKey("peer-a", keyMaterial(key2), 100, 50));

    BuildResult new_zero =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 100);
    CHECK(new_zero.ok);
    rsvp::auth::DecodedMessage decoded_new;
    AuthError error = AuthError::None;
    CHECK(MessageCodec::decode(new_zero.message, decoded_new, error));
    CHECK(decoded_new.integrity[0].object.key_id == key2);
    CHECK(b.process("peer-a", new_zero.message, 100).accepted);

    CHECK(b.process("peer-a", old_one.message, 120).accepted);

    VerifyResult retired = b.process("peer-a", old_two.message, 160);
    CHECK(!retired.accepted);
    CHECK(retired.error == AuthError::KeyExpired);
}

void testReplayAndRollback() {
    SessionConfig config = defaultConfig();
    config.replay_window = 4;
    SessionManager a(config);
    SessionManager b(config);
    installPeerKeys(a, b);

    std::vector<BuildResult> messages;
    for (int i = 0; i < 6; ++i) {
        messages.push_back(a.buildAuthenticatedMessage(
            "peer-b", MessageType::Path, {}, 0));
        CHECK(messages.back().ok);
    }

    CHECK(b.process("peer-a", messages[5].message, 0).accepted);
    CHECK(b.process("peer-a", messages[3].message, 0).accepted);
    VerifyResult duplicate = b.process("peer-a", messages[3].message, 0);
    CHECK(!duplicate.accepted);
    CHECK(duplicate.error == AuthError::Replay);
    VerifyResult old_outside_window =
        b.process("peer-a", messages[0].message, 0);
    CHECK(!old_outside_window.accepted);
    CHECK(old_outside_window.error == AuthError::Replay);

    Bytes rollback = signStandaloneMessage(
        MessageType::Path, secretBytes(), 0x123456789abcULL,
        SequenceNumber::fromParts(0, 1));
    VerifyResult rollback_result = b.process("peer-a", rollback, 0);
    CHECK(!rollback_result.accepted);
    CHECK(rollback_result.error == AuthError::SequenceRollback);
    CHECK(rollback_result.challenge_to_send.has_value());

    Bytes wrapped = signStandaloneMessage(
        MessageType::Path, secretBytes(), 0x123456789abcULL,
        SequenceNumber::fromParts(0, 1));
    SessionManager wrap_a(config);
    SessionManager wrap_b(config);
    installPeerKeys(wrap_a, wrap_b);
    Bytes maximum = signStandaloneMessage(
        MessageType::Path, secretBytes(), 0x123456789abcULL,
        SequenceNumber::fromParts(0xffffffffU, 0xffffffffU));
    CHECK(wrap_b.process("peer-a", maximum, 0).accepted);
    VerifyResult wrap = wrap_b.process("peer-a", wrapped, 0);
    CHECK(!wrap.accepted);
    CHECK(wrap.error == AuthError::SequenceWrap);

    SessionConfig exhausted_config = defaultConfig();
    exhausted_config.initial_restart_epoch = 0xffffffffU;
    exhausted_config.initial_message_counter = 0xffffffffU;
    SessionManager exhausted(exhausted_config);
    CHECK(exhausted.addKey("peer-b", keyMaterial(), 0));
    BuildResult maximum_send = exhausted.buildAuthenticatedMessage(
        "peer-b", MessageType::Path, {}, 0);
    CHECK(maximum_send.ok);
    CHECK(maximum_send.sequence ==
          SequenceNumber::fromParts(0xffffffffU, 0xffffffffU));
    BuildResult after_maximum = exhausted.buildAuthenticatedMessage(
        "peer-b", MessageType::Path, {}, 0);
    CHECK(!after_maximum.ok);
    CHECK(after_maximum.error == AuthError::SequenceExhausted);
}

void testDowngradeAndRevocation() {
    SessionConfig config = defaultConfig();
    SessionManager a(config);
    SessionManager b(config);
    installPeerKeys(a, b);

    Bytes unsigned_message;
    AuthError error = AuthError::None;
    CHECK(MessageCodec::encode(MessageType::Path, {}, unsigned_message,
                               error));
    VerifyResult missing = b.process("peer-a", unsigned_message, 0);
    CHECK(!missing.accepted);
    CHECK(missing.error == AuthError::MissingIntegrity);

    BuildResult authenticated =
        a.buildAuthenticatedMessage("peer-b", MessageType::Path, {}, 0);
    CHECK(authenticated.ok);
    VerifyResult normal = b.process("peer-a", authenticated.message, 0);
    CHECK(normal.accepted);

    CHECK(b.revokeKey("peer-a", 0x123456789abcULL, 0));
    VerifyResult revoked_key =
        b.process("peer-a", authenticated.message, 1);
    CHECK(!revoked_key.accepted);
    CHECK(revoked_key.error == AuthError::KeyRevoked);

    SessionManager optional_b(config);
    SessionManager optional_a(config);
    installPeerKeys(optional_a, optional_b);
    optional_b.setAuthenticationRequired("peer-a", false);
    CHECK(optional_b.process("peer-a", unsigned_message, 0).accepted);
    optional_b.revokeAuthentication("peer-a");
    VerifyResult revoked_auth =
        optional_b.process("peer-a", unsigned_message, 1);
    CHECK(!revoked_auth.accepted);
    CHECK(revoked_auth.error == AuthError::AuthenticationRevoked);
}

void testMultipleIntegrityAndHeaderValidation() {
    SessionConfig config = defaultConfig();
    SessionManager b(config);
    CHECK(b.addKey("peer-a", keyMaterial(), 0));

    Bytes message;
    AuthError error = AuthError::None;
    CHECK(MessageCodec::encode(MessageType::Path, {}, message, error));
    IntegrityObject first;
    first.key_id = 0x123456789abcULL;
    first.sequence = SequenceNumber::fromParts(1, 1);
    CHECK(MessageCodec::appendAndSign(message, first, secretBytes(), error));

    Bytes duplicate = message;
    duplicate.insert(duplicate.end(), message.end() - 52, message.end());
    duplicate[6] = 0U;
    duplicate[7] = 112U;
    VerifyResult result = b.process("peer-a", duplicate, 0);
    CHECK(!result.accepted);
    CHECK(result.error == AuthError::DuplicateIntegrity);

    Bytes bad_version = message;
    bad_version[0] = 0x20U;
    result = b.process("peer-a", bad_version, 0);
    CHECK(!result.accepted);
    CHECK(result.error == AuthError::InvalidVersion);

    Bytes bad_length = message;
    bad_length[7] = 56U;
    result = b.process("peer-a", bad_length, 0);
    CHECK(!result.accepted);
    CHECK(result.error == AuthError::InvalidMessageLength);
}

}  // namespace

int main() {
    testHmacSha256();
    testZeroedDigestAndCodec();
    testHandshakeResynchronization();
    testReceiverRestartChallenge();
    testChallengeExpiryAndCookieReplay();
    testKeyRotationOverlap();
    testReplayAndRollback();
    testDowngradeAndRevocation();
    testMultipleIntegrityAndHeaderValidation();

    if (failures == 0) {
        std::cout << "All RSVP authentication tests passed\n";
        return 0;
    }
    std::cerr << failures << " test assertion(s) failed\n";
    return 1;
}

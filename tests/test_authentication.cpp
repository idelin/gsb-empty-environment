#include "test_framework.hpp"

#include "u2f_fixtures.hpp"

#include "u2f/u2f.hpp"

#include <cstdint>
#include <iostream>
#include <string>

using namespace u2ftest;
using namespace u2ftest::fixtures;

namespace {

u2f::AuthenticationResult verify_auth(AuthenticationFixture& fixture,
                                      u2f::AuthenticationOptions& options) {
    return u2f::verify_authentication(u2f::Bytes(fixture.frame), fixture.client_data,
                                     options);
}

} // namespace

U2F_TEST("authentication: canonical frame verifies and advances counter") {
    AuthenticationFixture fixture = build_authentication_fixture(
        AuthenticationParameters{/*app_id=*/kAppId, /*origin=*/kOrigin,
                                 /*challenge=*/challenge_string(),
                                 /*counter=*/7u,
                                 /*user_private=*/kUserPrivateKey});
    u2f::AuthenticationOptions options = authentication_options(fixture, /*last=*/5);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    if (!result.ok()) {
        std::cout << "unexpected failure: " << result.detail << '\n';
    }
    CHECK_TRUE(result.ok());
    CHECK_TRUE(result.signature_valid);
    CHECK_EQ(result.error, u2f::Error::Ok);
    CHECK_EQ(result.user_presence, uint8_t(0x01));
    CHECK_EQ(result.counter, 7u);
    CHECK_EQ(result.next_counter, 7u);
    CHECK_FALSE(result.clone_detected);
    CHECK_EQ(result.counter_bytes[0], uint8_t(0x00));
    CHECK_EQ(result.counter_bytes[1], uint8_t(0x00));
    CHECK_EQ(result.counter_bytes[2], uint8_t(0x00));
    CHECK_EQ(result.counter_bytes[3], uint8_t(0x07));

    const u2f::Sha256Digest expected_app_hash = u2f::sha256(fixture.app_id);
    const u2f::Sha256Digest expected_client_hash = u2f::sha256(fixture.client_data);
    std::vector<uint8_t> expected_message;
    expected_message.insert(expected_message.end(), expected_app_hash.begin(),
                           expected_app_hash.end());
    expected_message.push_back(0x01);
    expected_message.insert(expected_message.end(), result.counter_bytes.begin(),
                            result.counter_bytes.end());
    expected_message.insert(expected_message.end(), expected_client_hash.begin(),
                            expected_client_hash.end());
    CHECK_EQ(result.signed_message, expected_message);
    CHECK_EQ(result.signed_message.size(), 32u + 1u + 4u + 32u);
}

U2F_TEST("authentication: userPresence=0 is blocked as silent signing") {
    AuthenticationFixture fixture = build_authentication_fixture();
    fixture.frame[0] = 0x00;
    u2f::AuthenticationOptions options = authentication_options(fixture, 0);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::UserPresenceNotSet);
    CHECK_FALSE(result.signature_valid);
}

U2F_TEST("authentication: reserved high presence bits rejected") {
    AuthenticationFixture fixture = build_authentication_fixture();
    fixture.frame[0] = 0x03; // presence bit plus a reserved bit
    u2f::AuthenticationOptions options = authentication_options(fixture, 0);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::UserPresenceReservedBits);
}

U2F_TEST("authentication: equal counter triggers replay/clone alert") {
    AuthenticationFixture fixture = build_authentication_fixture(
        AuthenticationParameters{kAppId, kOrigin, challenge_string(), 10u,
                                kUserPrivateKey});
    u2f::AuthenticationOptions options = authentication_options(fixture, /*last=*/10);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_TRUE(result.clone_detected);
    CHECK_EQ(result.error, u2f::Error::CounterEqualReplay);
    CHECK_FALSE(result.signature_valid);
}

U2F_TEST("authentication: counter rollback triggers clone alert and block") {
    AuthenticationFixture fixture = build_authentication_fixture(
        AuthenticationParameters{kAppId, kOrigin, challenge_string(), 4u,
                                kUserPrivateKey});
    u2f::AuthenticationOptions options = authentication_options(fixture, /*last=*/5);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_TRUE(result.clone_detected);
    CHECK_EQ(result.error, u2f::Error::CounterRollback);
    CHECK_FALSE(result.signature_valid);
}

U2F_TEST("authentication: strict greater counter is accepted and persisted value returned") {
    AuthenticationFixture fixture = build_authentication_fixture(
        AuthenticationParameters{kAppId, kOrigin, challenge_string(), 11u,
                                kUserPrivateKey});
    u2f::AuthenticationOptions options = authentication_options(fixture, /*last=*/10);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_TRUE(result.ok());
    CHECK_TRUE(result.signature_valid);
    CHECK_FALSE(result.clone_detected);
    CHECK_EQ(result.next_counter, 11u);
}

U2F_TEST("authentication: replayed assertion after counter update is detected") {
    AuthenticationFixture fixture = build_authentication_fixture(
        AuthenticationParameters{kAppId, kOrigin, challenge_string(), 1u,
                                kUserPrivateKey});

    u2f::AuthenticationOptions first_options = authentication_options(fixture, /*last=*/0);
    const u2f::AuthenticationResult first = verify_auth(fixture, first_options);
    CHECK_TRUE(first.ok());

    // Database persisted next_counter; the same captured frame is replayed.
    u2f::AuthenticationOptions replay_options =
        authentication_options(fixture, first.next_counter);
    const u2f::AuthenticationResult replay = verify_auth(fixture, replay_options);
    CHECK_FALSE(replay.ok());
    CHECK_TRUE(replay.clone_detected);
    CHECK_EQ(replay.error, u2f::Error::CounterEqualReplay);
}

U2F_TEST("authentication: getAssertion typ cannot be swapped to finishEnrollment") {
    AuthenticationFixture fixture = build_authentication_fixture();
    fixture.client_data =
        make_client_data(kClientDataTypeRegistration, fixture.challenge, fixture.origin);
    u2f::AuthenticationOptions options = authentication_options(fixture, 0);

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::ClientDataTypMismatch);
}

U2F_TEST("authentication: challenge and origin enforced against FacetID") {
    AuthenticationFixture challenge_fixture = build_authentication_fixture();
    u2f::AuthenticationOptions challenge_options =
        authentication_options(challenge_fixture, 0);
    challenge_options.expected_challenge = "single-use-challenge-now-consumed";
    CHECK_EQ(verify_auth(challenge_fixture, challenge_options).error,
             u2f::Error::ChallengeMismatch);

    AuthenticationFixture origin_fixture = build_authentication_fixture();
    u2f::AuthenticationOptions origin_options = authentication_options(origin_fixture, 0);
    origin_options.expected_origin = "https://attacker.example";
    const u2f::AuthenticationResult result = verify_auth(origin_fixture, origin_options);
    CHECK_EQ(result.error, u2f::Error::OriginMismatch);
}

U2F_TEST("authentication: cross-site AppID swap breaks signature") {
    AuthenticationFixture fixture = build_authentication_fixture();
    u2f::AuthenticationOptions options = authentication_options(fixture, 0);
    options.app_id = "https://phishing.example/appid";

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::SignatureVerificationFailed);
}

U2F_TEST("authentication: signature under another registered key rejected") {
    AuthenticationFixture fixture = build_authentication_fixture();
    const u2f::P256PublicKey other_key =
        p256::public_key_from_private(kAttestationPrivateKey.data());
    u2f::AuthenticationOptions options = authentication_options(fixture, 0);
    options.registered_public_key = &other_key;

    const u2f::AuthenticationResult result = verify_auth(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::SignatureVerificationFailed);
}

U2F_TEST("authentication: tampered signature and framing rejected") {
    AuthenticationFixture tampered = build_authentication_fixture();
    tampered.frame[tampered.frame.size() - 3] ^= 0x01;
    u2f::AuthenticationOptions tampered_options = authentication_options(tampered, 0);
    CHECK_EQ(verify_auth(tampered, tampered_options).error,
             u2f::Error::SignatureVerificationFailed);

    AuthenticationFixture trailing = build_authentication_fixture();
    trailing.frame.push_back(0x00);
    u2f::AuthenticationOptions trailing_options = authentication_options(trailing, 0);
    CHECK_EQ(verify_auth(trailing, trailing_options).error, u2f::Error::TrailingBytes);

    AuthenticationFixture bad_sw = build_authentication_fixture();
    bad_sw.frame[bad_sw.frame.size() - 1] = 0x01;
    u2f::AuthenticationOptions bad_sw_options = authentication_options(bad_sw, 0);
    CHECK_EQ(verify_auth(bad_sw, bad_sw_options).error, u2f::Error::BadStatusWord);

    AuthenticationFixture truncated = build_authentication_fixture();
    truncated.frame.resize(3);
    u2f::AuthenticationOptions truncated_options = authentication_options(truncated, 0);
    CHECK_FALSE(verify_auth(truncated, truncated_options).ok());
}

U2F_TEST("authentication: missing callback and registered key rejected") {
    AuthenticationFixture fixture = build_authentication_fixture();
    u2f::AuthenticationOptions options = authentication_options(fixture, 0);
    options.verify = nullptr;
    CHECK_EQ(verify_auth(fixture, options).error, u2f::Error::CallbackMissing);

    u2f::AuthenticationOptions null_key_options = authentication_options(fixture, 0);
    null_key_options.registered_public_key = nullptr;
    CHECK_EQ(verify_auth(fixture, null_key_options).error, u2f::Error::InvalidArgument);
}

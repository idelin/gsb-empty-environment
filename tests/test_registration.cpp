#include "test_framework.hpp"

#include "hex.hpp"
#include "u2f_fixtures.hpp"

#include "u2f/u2f.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace u2ftest;
using namespace u2ftest::fixtures;

namespace {

constexpr std::string_view kKatPublicKeyHex =
    "045aeb1cfa354894766dd4c4bb1c7ba115dc6775599fae6c29a2b768d12d99fb"
    "674d2069702d2f21d48e7614d89a495a663e6b79320b6e08350307a1eea91fd197";

constexpr std::string_view kKatSignatureDerHex =
    "30440220110c75dc464558fbe2c6210e1b9f85720087c5136d5b1ac86c9691ed2b09fd66"
    "022073dc2b9e0c06b9a3a6b4fa064e5d875239a76500c65798e29f6b1f1738fd3b8c";

std::array<uint8_t, 65> kat_public_key() {
    std::array<uint8_t, 65> key{};
    const std::vector<uint8_t> bytes = hex::decode(kKatPublicKeyHex);
    CHECK_EQ(bytes.size(), 65u);
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return key;
}

u2f::RegistrationResult verify_fixture(RegistrationFixture& fixture,
                                       u2f::RegistrationOptions& options) {
    return u2f::verify_registration(u2f::Bytes(fixture.frame), fixture.client_data,
                                   options);
}

} // namespace

U2F_TEST("registration: canonical frame parses and attestation signature verifies") {
    RegistrationFixture fixture = build_registration_fixture();
    u2f::RegistrationOptions options = registration_options(fixture);

    const u2f::RegistrationResult result = verify_fixture(fixture, options);
    if (!result.ok()) {
        std::cout << "unexpected failure: " << result.detail << '\n';
    }
    CHECK_TRUE(result.ok());
    CHECK_TRUE(result.signature_valid);
    CHECK_EQ(result.error, u2f::Error::Ok);

    CHECK_EQ(result.user_public_key.bytes[0], uint8_t(0x04));
    CHECK_EQ(result.user_public_key.bytes, fixture.user_key.bytes);
    CHECK_EQ(result.attestation_public_key.bytes, fixture.attestation_key.bytes);
    CHECK_EQ(result.key_handle, fixture.key_handle);
    CHECK_TRUE(result.attestation_certificate.size() > 32u);
    CHECK_EQ(result.attestation_certificate[0], uint8_t(0x30));

    // Exact U2F registration signed message construction.
    const u2f::Sha256Digest expected_app_hash = u2f::sha256(fixture.app_id);
    const u2f::Sha256Digest expected_client_hash = u2f::sha256(fixture.client_data);
    std::vector<uint8_t> expected_message;
    expected_message.push_back(0x00);
    expected_message.insert(expected_message.end(), expected_app_hash.begin(),
                            expected_app_hash.end());
    expected_message.insert(expected_message.end(), expected_client_hash.begin(),
                            expected_client_hash.end());
    expected_message.insert(expected_message.end(), fixture.key_handle.begin(),
                            fixture.key_handle.end());
    expected_message.insert(expected_message.end(), fixture.user_key.bytes.begin(),
                            fixture.user_key.bytes.end());
    CHECK_EQ(result.signed_message, expected_message);
    CHECK_EQ(result.app_id_hash, expected_app_hash);
    CHECK_EQ(result.client_data_hash, expected_client_hash);
    CHECK_EQ(result.signed_message.size(), 1u + 32u + 32u + 64u + 65u);
}

U2F_TEST("registration: test P-256 callback matches independent LibreSSL KAT") {
    const std::array<uint8_t, 65> expected_key = kat_public_key();
    const std::vector<uint8_t> signature_der = hex::decode(kKatSignatureDerHex);

    u2f::P256PublicKey key{};
    key.bytes = expected_key;
    u2f::P256Signature signature{};
    u2f::Error error = u2f::Error::Ok;
    CHECK_TRUE(u2f::der::parse_ecdsa_signature(u2f::Bytes(signature_der), signature, error));

    const u2f::Sha256Digest abc_digest = u2f::sha256("abc");
    CHECK_TRUE(p256::verify_digest(key, abc_digest.data(), signature));

    const u2f::Sha256Digest abd_digest = u2f::sha256("abd");
    CHECK_FALSE(p256::verify_digest(key, abd_digest.data(), signature));

    // The deterministic fixture attestation key is the same KAT key pair.
    RegistrationFixture fixture = build_registration_fixture();
    CHECK_EQ(fixture.attestation_key.bytes, expected_key);
}

U2F_TEST("registration: reserved byte must be 0x05") {
    RegistrationFixture fixture = build_registration_fixture();
    fixture.frame[0] = 0x00;
    u2f::RegistrationOptions options = registration_options(fixture);

    const u2f::RegistrationResult result = verify_fixture(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::BadReservedByte);
    CHECK_FALSE(result.signature_valid);
}

U2F_TEST("registration: user public key must be uncompressed 0x04 point") {
    RegistrationFixture fixture = build_registration_fixture();
    fixture.frame[1] = 0x03; // first byte of the 65-byte public key
    u2f::RegistrationOptions options = registration_options(fixture);

    const u2f::RegistrationResult result = verify_fixture(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::BadPublicKeyPoint);
}

U2F_TEST("registration: truncated and trailing frames and bad status word rejected") {
    RegistrationFixture truncated = build_registration_fixture();
    truncated.frame.resize(truncated.frame.size() - 1);
    u2f::RegistrationOptions truncated_options = registration_options(truncated);
    CHECK_EQ(verify_fixture(truncated, truncated_options).error,
             u2f::Error::TruncatedFrame);

    RegistrationFixture trailing = build_registration_fixture();
    trailing.frame.push_back(0x00);
    u2f::RegistrationOptions trailing_options = registration_options(trailing);
    CHECK_EQ(verify_fixture(trailing, trailing_options).error,
             u2f::Error::TrailingBytes);

    RegistrationFixture bad_sw = build_registration_fixture();
    bad_sw.frame[bad_sw.frame.size() - 2] = 0x00;
    bad_sw.frame[bad_sw.frame.size() - 1] = 0x00;
    u2f::RegistrationOptions bad_sw_options = registration_options(bad_sw);
    CHECK_EQ(verify_fixture(bad_sw, bad_sw_options).error, u2f::Error::BadStatusWord);

    RegistrationFixture short_frame = build_registration_fixture();
    short_frame.frame.assign(short_frame.frame.begin(), short_frame.frame.begin() + 10);
    u2f::RegistrationOptions short_options = registration_options(short_frame);
    CHECK_FALSE(verify_fixture(short_frame, short_options).ok());
}

U2F_TEST("registration: finishEnrollment typ cannot be swapped to getAssertion") {
    RegistrationFixture fixture = build_registration_fixture();
    fixture.client_data = make_client_data(kClientDataTypeAuthentication,
                                            fixture.challenge, fixture.origin);
    u2f::RegistrationOptions options = registration_options(fixture);

    const u2f::RegistrationResult result = verify_fixture(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::ClientDataTypMismatch);
}

U2F_TEST("registration: challenge and origin policy enforced") {
    RegistrationFixture challenge_fixture = build_registration_fixture();
    u2f::RegistrationOptions challenge_options = registration_options(challenge_fixture);
    challenge_options.expected_challenge = "outstanding-challenge-xyz";
    CHECK_EQ(verify_fixture(challenge_fixture, challenge_options).error,
             u2f::Error::ChallengeMismatch);

    RegistrationFixture origin_fixture = build_registration_fixture();
    u2f::RegistrationOptions origin_options = registration_options(origin_fixture);
    origin_options.expected_origin = "https://evil.example";
    CHECK_EQ(verify_fixture(origin_fixture, origin_options).error,
             u2f::Error::OriginMismatch);
}

U2F_TEST("registration: AppID binding fails signature verification for another site") {
    RegistrationFixture fixture = build_registration_fixture();
    u2f::RegistrationOptions options = registration_options(fixture);
    // Same Origin/FacetID but a different AppID string changes the signed
    // application parameter, so the attestation signature no longer matches.
    options.app_id = "https://other.example/appid";

    const u2f::RegistrationResult result = verify_fixture(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::SignatureVerificationFailed);
}

U2F_TEST("registration: tampered signature byte rejected by callback") {
    RegistrationFixture fixture = build_registration_fixture();
    fixture.frame[fixture.frame.size() - 3] ^= 0x01; // last signature byte
    u2f::RegistrationOptions options = registration_options(fixture);

    const u2f::RegistrationResult result = verify_fixture(fixture, options);
    CHECK_FALSE(result.ok());
    CHECK_EQ(result.error, u2f::Error::SignatureVerificationFailed);
}

U2F_TEST("registration: missing callback and empty options rejected") {
    RegistrationFixture fixture = build_registration_fixture();
    u2f::RegistrationOptions options = registration_options(fixture);
    options.verify = nullptr;
    CHECK_EQ(verify_fixture(fixture, options).error, u2f::Error::CallbackMissing);

    u2f::RegistrationOptions empty_options;
    const u2f::RegistrationResult result =
        u2f::verify_registration(fixture.frame, fixture.client_data, empty_options);
    CHECK_EQ(result.error, u2f::Error::CallbackMissing);
}

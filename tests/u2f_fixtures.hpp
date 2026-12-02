#pragma once

// Deterministic builders for well-formed U2F registration/authentication
// frames and clientData JSON, using the self-contained P-256 test crypto.

#include "test_framework.hpp"
#include "p256_test.hpp"

#include "u2f/base64.hpp"
#include "u2f/u2f.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u2ftest::fixtures {

using u2f::kClientDataTypeAuthentication;
using u2f::kClientDataTypeRegistration;

// Keypair #1 (also the OpenSSL/LibreSSL KAT keypair) used as the U2F
// attestation key.
inline constexpr std::array<uint8_t, 32> kAttestationPrivateKey = {
    0x76, 0xF0, 0x6F, 0x81, 0xE0, 0x99, 0x7E, 0x5C,
    0xBC, 0xD6, 0x66, 0x53, 0x41, 0xA0, 0xCB, 0x17,
    0x3F, 0x81, 0x26, 0x7E, 0x36, 0x17, 0x5B, 0xCE,
    0xD5, 0x01, 0x4C, 0xCA, 0xE2, 0xE2, 0xA8, 0x6B};

// Keypair #2 used as the registered user credential key.
inline constexpr std::array<uint8_t, 32> kUserPrivateKey = {
    0x64, 0x8F, 0x88, 0xEF, 0x8B, 0x94, 0xB3, 0x83,
    0x42, 0xA4, 0xF0, 0x95, 0x16, 0x8F, 0xE8, 0x6A,
    0xD5, 0x69, 0x31, 0x2C, 0xEF, 0xFB, 0x97, 0x68,
    0xC8, 0x37, 0x1D, 0x0E, 0xD1, 0x6A, 0x76, 0xC9};

inline constexpr std::array<uint8_t, 32> kChallengeBytes = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};

inline constexpr std::string_view kAppId = "https://example.com/appid";
inline constexpr std::string_view kOrigin = "https://example.com";

inline std::string challenge_string() {
    return u2f::base64url_encode(
        u2f::Bytes(kChallengeBytes.data(), kChallengeBytes.size()));
}

inline std::vector<uint8_t> bytes_from_string(std::string_view text) {
    return std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(text.data()),
                                reinterpret_cast<const uint8_t*>(text.data()) + text.size());
}

inline std::vector<uint8_t> concat_bytes(std::initializer_list<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> result;
    for (const auto& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

inline std::vector<uint8_t> der_length(std::size_t length) {
    if (length < 0x80u) {
        return {static_cast<uint8_t>(length)};
    }
    if (length <= 0xFFu) {
        return {0x81, static_cast<uint8_t>(length)};
    }
    if (length <= 0xFFFFu) {
        return {0x82, static_cast<uint8_t>((length >> 8) & 0xFFu),
                static_cast<uint8_t>(length & 0xFFu)};
    }
    return {0x83, static_cast<uint8_t>((length >> 16) & 0xFFu),
            static_cast<uint8_t>((length >> 8) & 0xFFu), static_cast<uint8_t>(length & 0xFFu)};
}

inline std::vector<uint8_t> der_tlv(uint8_t tag, const std::vector<uint8_t>& content) {
    std::vector<uint8_t> result = der_length(content.size());
    result.insert(result.begin(), tag);
    result.insert(result.end(), content.begin(), content.end());
    return result;
}

inline std::vector<uint8_t> der_integer(const uint8_t* big_endian, std::size_t length) {
    std::size_t start = 0;
    while (start + 1 < length && big_endian[start] == 0x00) {
        ++start;
    }
    std::vector<uint8_t> body(big_endian + start, big_endian + length);
    if (!body.empty() && (body[0] & 0x80u) != 0) {
        body.insert(body.begin(), 0x00);
    }
    return der_tlv(0x02, body);
}

inline std::vector<uint8_t> der_ecdsa_signature(const u2f::P256Signature& signature) {
    return der_tlv(0x30, concat_bytes({der_integer(signature.r.data(), 32),
                                       der_integer(signature.s.data(), 32)}));
}

// Build a minimal but structurally valid DER X.509 certificate carrying the
// attestation P-256 key in subjectPublicKeyInfo. The certificate is
// self-signed by the attestation key (chain validation is out of scope for the
// verification core, which only needs the embedded attestation public key).
inline std::vector<uint8_t> build_attestation_certificate(
    const u2f::P256PublicKey& attestation_key, const uint8_t attestation_private[32]) {
    const std::vector<uint8_t> oid_ec_public_key =
        der_tlv(0x06, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01});
    const std::vector<uint8_t> oid_prime256v1 =
        der_tlv(0x06, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07});
    const std::vector<uint8_t> spki_algorithm =
        der_tlv(0x30, concat_bytes({oid_ec_public_key, oid_prime256v1}));

    const std::vector<uint8_t> oid_ecdsa_sha256 =
        der_tlv(0x06, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02});
    const std::vector<uint8_t> signature_algorithm = der_tlv(0x30, oid_ecdsa_sha256);

    const std::vector<uint8_t> common_name =
        der_tlv(0x0C, bytes_from_string("U2F Test Attestation CA"));
    const std::vector<uint8_t> rdn_set = der_tlv(0x31, common_name);
    const std::vector<uint8_t> name = der_tlv(0x30, rdn_set);

    const std::vector<uint8_t> not_before = der_tlv(0x17, bytes_from_string("250101000000Z"));
    const std::vector<uint8_t> not_after = der_tlv(0x17, bytes_from_string("350101000000Z"));
    const std::vector<uint8_t> validity =
        der_tlv(0x30, concat_bytes({not_before, not_after}));

    const std::vector<uint8_t> version = der_tlv(0xA0, der_tlv(0x02, {0x02}));
    const std::vector<uint8_t> serial = der_tlv(0x02, {0x01, 0x02, 0x03, 0x04});

    std::vector<uint8_t> point_bitstring_content{0x00};
    point_bitstring_content.insert(point_bitstring_content.end(),
                                  attestation_key.bytes.begin(),
                                  attestation_key.bytes.end());
    const std::vector<uint8_t> subject_public_key = der_tlv(0x03, point_bitstring_content);
    const std::vector<uint8_t> spki =
        der_tlv(0x30, concat_bytes({spki_algorithm, subject_public_key}));

    const std::vector<uint8_t> tbs_certificate = der_tlv(
        0x30, concat_bytes({version, serial, signature_algorithm, name, validity, name, spki}));

    const u2f::Sha256Digest tbs_hash = u2f::sha256(tbs_certificate.data(),
                                                   tbs_certificate.size());
    u2f::P256Signature certificate_signature{};
    p256::sign_digest(attestation_private, tbs_hash.data(), certificate_signature);
    const std::vector<uint8_t> certificate_signature_der =
        der_ecdsa_signature(certificate_signature);
    const std::vector<uint8_t> signature_bitstring =
        der_tlv(0x03, concat_bytes({std::vector<uint8_t>{0x00},
                                     certificate_signature_der}));

    return der_tlv(0x30, concat_bytes({tbs_certificate, signature_algorithm,
                                       signature_bitstring}));
}

inline std::string make_client_data(std::string_view typ, std::string_view challenge,
                                   std::string_view origin) {
    std::string json = "{\"typ\":\"";
    json += typ;
    json += "\",\"challenge\":\"";
    json += challenge;
    json += "\",\"origin\":\"";
    json += origin;
    json += "\"}";
    return json;
}

inline std::vector<uint8_t> deterministic_key_handle(std::size_t length, uint8_t seed) {
    std::vector<uint8_t> handle(length);
    for (std::size_t i = 0; i < length; ++i) {
        handle[i] = static_cast<uint8_t>(static_cast<unsigned>(seed) +
                                         static_cast<unsigned>(i) * 13u + 7u);
    }
    return handle;
}

struct RegistrationFixture {
    std::vector<uint8_t> frame;
    std::string client_data;
    std::string app_id = std::string(kAppId);
    std::string challenge = challenge_string();
    std::string origin = std::string(kOrigin);
    u2f::P256PublicKey user_key{};
    u2f::P256PublicKey attestation_key{};
    std::vector<uint8_t> key_handle;
};

struct RegistrationParameters {
    std::string_view app_id = kAppId;
    std::string_view origin = kOrigin;
    std::string challenge = challenge_string();
    std::vector<uint8_t> key_handle = deterministic_key_handle(64, 0x10);
    std::array<uint8_t, 32> user_private = kUserPrivateKey;
    std::array<uint8_t, 32> attestation_private = kAttestationPrivateKey;
};

inline RegistrationFixture build_registration_fixture(const RegistrationParameters& params = {}) {
    RegistrationFixture fixture;
    fixture.app_id = std::string(params.app_id);
    fixture.origin = std::string(params.origin);
    fixture.challenge = params.challenge;
    fixture.key_handle = params.key_handle;

    fixture.user_key = p256::public_key_from_private(params.user_private.data());
    fixture.attestation_key =
        p256::public_key_from_private(params.attestation_private.data());

    fixture.client_data =
        make_client_data(kClientDataTypeRegistration, fixture.challenge, fixture.origin);

    const u2f::Sha256Digest app_hash = u2f::sha256(fixture.app_id);
    const u2f::Sha256Digest client_hash = u2f::sha256(fixture.client_data);

    std::vector<uint8_t> signed_message;
    signed_message.push_back(0x00);
    signed_message.insert(signed_message.end(), app_hash.begin(), app_hash.end());
    signed_message.insert(signed_message.end(), client_hash.begin(), client_hash.end());
    signed_message.insert(signed_message.end(), fixture.key_handle.begin(),
                           fixture.key_handle.end());
    signed_message.insert(signed_message.end(), fixture.user_key.bytes.begin(),
                           fixture.user_key.bytes.end());

    const u2f::Sha256Digest message_hash =
        u2f::sha256(signed_message.data(), signed_message.size());
    u2f::P256Signature attestation_signature{};
    p256::sign_digest(params.attestation_private.data(), message_hash.data(),
                      attestation_signature);
    const std::vector<uint8_t> signature_der =
        der_ecdsa_signature(attestation_signature);
    const std::vector<uint8_t> certificate_der =
        build_attestation_certificate(fixture.attestation_key,
                                      params.attestation_private.data());

    fixture.frame.push_back(0x05);
    fixture.frame.insert(fixture.frame.end(), fixture.user_key.bytes.begin(),
                         fixture.user_key.bytes.end());
    CHECK_TRUE(fixture.key_handle.size() <= 0xFFu);
    fixture.frame.push_back(static_cast<uint8_t>(fixture.key_handle.size()));
    fixture.frame.insert(fixture.frame.end(), fixture.key_handle.begin(),
                          fixture.key_handle.end());
    fixture.frame.insert(fixture.frame.end(), certificate_der.begin(), certificate_der.end());
    fixture.frame.insert(fixture.frame.end(), signature_der.begin(), signature_der.end());
    fixture.frame.push_back(0x90);
    fixture.frame.push_back(0x00);
    return fixture;
}

struct AuthenticationFixture {
    std::vector<uint8_t> frame;
    std::string client_data;
    std::string app_id = std::string(kAppId);
    std::string challenge = challenge_string();
    std::string origin = std::string(kOrigin);
    u2f::P256PublicKey registered_key{};
    uint32_t counter = 1;
};

struct AuthenticationParameters {
    std::string_view app_id = kAppId;
    std::string_view origin = kOrigin;
    std::string challenge = challenge_string();
    uint32_t counter = 1;
    std::array<uint8_t, 32> user_private = kUserPrivateKey;
};

inline AuthenticationFixture build_authentication_fixture(
    const AuthenticationParameters& params = {}) {
    AuthenticationFixture fixture;
    fixture.app_id = std::string(params.app_id);
    fixture.origin = std::string(params.origin);
    fixture.challenge = params.challenge;
    fixture.counter = params.counter;
    fixture.registered_key = p256::public_key_from_private(params.user_private.data());

    fixture.client_data =
        make_client_data(kClientDataTypeAuthentication, fixture.challenge, fixture.origin);

    const u2f::Sha256Digest app_hash = u2f::sha256(fixture.app_id);
    const u2f::Sha256Digest client_hash = u2f::sha256(fixture.client_data);

    std::vector<uint8_t> signed_message;
    signed_message.insert(signed_message.end(), app_hash.begin(), app_hash.end());
    signed_message.push_back(0x01);
    uint8_t counter_bytes[4];
    u2f::der::write_be32(counter_bytes, fixture.counter);
    signed_message.insert(signed_message.end(), counter_bytes, counter_bytes + 4);
    signed_message.insert(signed_message.end(), client_hash.begin(), client_hash.end());

    const u2f::Sha256Digest message_hash =
        u2f::sha256(signed_message.data(), signed_message.size());
    u2f::P256Signature signature{};
    p256::sign_digest(params.user_private.data(), message_hash.data(), signature);
    const std::vector<uint8_t> signature_der = der_ecdsa_signature(signature);

    fixture.frame.push_back(0x01);
    fixture.frame.insert(fixture.frame.end(), counter_bytes, counter_bytes + 4);
    fixture.frame.insert(fixture.frame.end(), signature_der.begin(), signature_der.end());
    fixture.frame.push_back(0x90);
    fixture.frame.push_back(0x00);
    return fixture;
}

inline u2f::RegistrationOptions registration_options(const RegistrationFixture& fixture) {
    u2f::RegistrationOptions options;
    options.app_id = fixture.app_id;
    options.expected_challenge = fixture.challenge;
    options.expected_origin = fixture.origin;
    options.verify = &p256::library_verify_callback;
    return options;
}

inline u2f::AuthenticationOptions authentication_options(
    const AuthenticationFixture& fixture, uint32_t last_counter) {
    u2f::AuthenticationOptions options;
    options.app_id = fixture.app_id;
    options.expected_challenge = fixture.challenge;
    options.expected_origin = fixture.origin;
    options.registered_public_key = &fixture.registered_key;
    options.last_counter = last_counter;
    options.verify = &p256::library_verify_callback;
    return options;
}

} // namespace u2ftest::fixtures

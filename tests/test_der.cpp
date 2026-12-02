#include "test_framework.hpp"

#include "hex.hpp"
#include "u2f/base64.hpp"
#include "u2f/der.hpp"
#include "u2f/u2f.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "u2f_fixtures.hpp"

namespace {

constexpr std::string_view kOpenSslSignatureDer =
    "30440220110c75dc464558fbe2c6210e1b9f85720087c5136d5b1ac86c9691ed2b09fd66"
    "022073dc2b9e0c06b9a3a6b4fa064e5d875239a76500c65798e29f6b1f1738fd3b8c";

} // namespace

U2F_TEST("der read_tlv decodes short and long form lengths strictly") {
    const std::vector<uint8_t> short_tlv = {0x30, 0x03, 0x01, 0x02, 0x03};
    u2f::der::Tlv tlv{};
    u2f::Error error = u2f::Error::Ok;
    CHECK_TRUE(u2f::der::read_tlv(u2f::Bytes(short_tlv), tlv, error));
    CHECK_EQ(error, u2f::Error::Ok);
    CHECK_EQ(tlv.tag, uint8_t(0x30));
    CHECK_EQ(tlv.content_size, 3u);
    CHECK_EQ(tlv.total_size, 5u);

    const std::vector<uint8_t> long_content(300, 0xAA);
    const std::vector<uint8_t> long_tlv = u2ftest::fixtures::der_tlv(0x30, long_content);
    CHECK_EQ(long_tlv[1], uint8_t(0x82));
    u2f::der::Tlv long_tlv_info{};
    CHECK_TRUE(u2f::der::read_tlv(u2f::Bytes(long_tlv), long_tlv_info, error));
    CHECK_EQ(long_tlv_info.content_size, 300u);
    CHECK_EQ(long_tlv_info.total_size, long_tlv.size());

    // Indefinite length is rejected.
    const std::vector<uint8_t> indefinite = {0x30, 0x80, 0x00};
    CHECK_FALSE(u2f::der::read_tlv(u2f::Bytes(indefinite), tlv, error));

    // Non-minimal long-form length rejected.
    const std::vector<uint8_t> non_minimal = {0x30, 0x81, 0x00, 0x05};
    CHECK_FALSE(u2f::der::read_tlv(u2f::Bytes(non_minimal), tlv, error));

    // Absurd 8-octet length that cannot fit the buffer is rejected.
    const std::vector<uint8_t> huge_length = {0x30, 0x88, 0xFF, 0xFF, 0xFF,
                                              0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK_FALSE(u2f::der::read_tlv(u2f::Bytes(huge_length), tlv, error));
}

U2F_TEST("der parses real LibreSSL ECDSA signature and normalizes r/s") {
    const std::vector<uint8_t> signature_der = u2ftest::hex::decode(kOpenSslSignatureDer);
    u2f::P256Signature signature{};
    u2f::Error error = u2f::Error::Ok;
    CHECK_TRUE(u2f::der::parse_ecdsa_signature(u2f::Bytes(signature_der), signature, error));
    CHECK_EQ(error, u2f::Error::Ok);

    const std::vector<uint8_t> expected_r = u2ftest::hex::decode(
        "110c75dc464558fbe2c6210e1b9f85720087c5136d5b1ac86c9691ed2b09fd66");
    const std::vector<uint8_t> expected_s = u2ftest::hex::decode(
        "73dc2b9e0c06b9a3a6b4fa064e5d875239a76500c65798e29f6b1f1738fd3b8c");
    CHECK_TRUE(std::equal(signature.r.begin(), signature.r.end(), expected_r.begin()));
    CHECK_TRUE(std::equal(signature.s.begin(), signature.s.end(), expected_s.begin()));
}

U2F_TEST("der rejects trailing bytes and truncation in signature TLV") {
    const std::vector<uint8_t> signature_der = u2ftest::hex::decode(kOpenSslSignatureDer);
    u2f::P256Signature signature{};
    u2f::Error error = u2f::Error::Ok;

    std::vector<uint8_t> trailing = signature_der;
    trailing.push_back(0x00);
    CHECK_FALSE(u2f::der::parse_ecdsa_signature(u2f::Bytes(trailing), signature, error));
    CHECK_EQ(error, u2f::Error::SignatureEncodingError);

    std::vector<uint8_t> truncated(signature_der.begin(), signature_der.end() - 2);
    CHECK_FALSE(u2f::der::parse_ecdsa_signature(u2f::Bytes(truncated), signature, error));

    // Non-minimal INTEGER encoding (leading 0x00 where the next byte is not
    // sign-set) must be rejected.
    const std::vector<uint8_t> bad_integer = u2ftest::hex::decode(
        "300a02050000000001020101");
    CHECK_FALSE(u2f::der::parse_ecdsa_signature(u2f::Bytes(bad_integer), signature, error));
}

U2F_TEST("der extracts P-256 key from generated attestation certificate") {
    const u2f::P256PublicKey attestation_key =
        u2ftest::p256::public_key_from_private(
            u2ftest::fixtures::kAttestationPrivateKey.data());
    const std::vector<uint8_t> certificate =
        u2ftest::fixtures::build_attestation_certificate(
            attestation_key, u2ftest::fixtures::kAttestationPrivateKey.data());

    u2f::P256PublicKey extracted{};
    u2f::Error error = u2f::Error::Ok;
    CHECK_TRUE(u2f::der::extract_p256_public_key(u2f::Bytes(certificate), extracted, error));
    CHECK_EQ(error, u2f::Error::Ok);
    CHECK_EQ(extracted.bytes, attestation_key.bytes);
}

U2F_TEST("base64url challenge round-trips and matches fixture bytes") {
    const std::string encoded = u2f::base64url_encode(
        u2f::Bytes(u2ftest::fixtures::kChallengeBytes.data(),
                   u2ftest::fixtures::kChallengeBytes.size()));
    CHECK_EQ(encoded, u2ftest::fixtures::challenge_string());

    std::vector<uint8_t> decoded;
    CHECK_TRUE(u2f::base64url_decode(encoded, decoded));
    CHECK_TRUE(std::equal(decoded.begin(), decoded.end(),
                          u2ftest::fixtures::kChallengeBytes.begin()));

    CHECK_EQ(u2f::base64url_encode(u2f::Bytes()), std::string());
    std::vector<uint8_t> zeros;
    CHECK_TRUE(u2f::base64url_decode("AAAA", zeros));
    CHECK_EQ(zeros.size(), 3u);
    CHECK_TRUE(zeros[0] == 0 && zeros[1] == 0 && zeros[2] == 0);
    CHECK_FALSE(u2f::base64url_decode("not base64!!", zeros));
}

U2F_TEST("constant-time compare behaves correctly") {
    CHECK_TRUE(u2f::constant_time_equal(std::string_view("abc"), std::string_view("abc")));
    CHECK_FALSE(u2f::constant_time_equal(std::string_view("abc"), std::string_view("abd")));
    CHECK_FALSE(u2f::constant_time_equal(std::string_view("abc"), std::string_view("ab")));
}

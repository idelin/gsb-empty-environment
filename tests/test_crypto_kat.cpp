// Known-answer and round-trip checks for the test-only AES-128-CCM support.
// These guard the test oracle itself so that scenario failures are meaningful.

#include "support/aes128_ccm.hpp"
#include "support/frame_builder.hpp"
#include "support/test_framework.hpp"

#include <array>
#include <cstdint>
#include <vector>

using namespace knxtest;
using knxfw::Byte;

KNX_TEST(test_aes128_fips197_known_answer) {
    const Aes128Key key = {
        {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
         0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F}};
    const AesBlock plaintext = {
        {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
         0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}};
    const AesBlock expected = {
        {0x69, 0xC4, 0xE0, 0xD8, 0x6A, 0x7B, 0x04, 0x30,
         0xD8, 0xCD, 0xB7, 0x80, 0x70, 0xB4, 0xC5, 0x5A}};

    const AesBlock actual = aes128EncryptBlock(key, plaintext);
    CHECK(actual == expected);
}

KNX_TEST(test_ccm_roundtrip_knx_14_byte_nonce) {
    const Aes128Key key = kTestSessionKey;
    const std::array<Byte, 14> nonce = {
        {0x01, 0x00, 0x00, 0x00, 0x00, 0x01,  // sequence
         0x00, 0x11, 0x22, 0x33, 0x44, 0x55,  // serial
         0x00, 0x01}};                        // message tag
    const ByteVector aad(22, 0x5A);
    const ByteVector plaintext = {0x11, 0x00, 0xBC, 0xE0, 0x11,
                                   0x01, 0x09, 0x01, 0x02, 0x00, 0x81};

    const CcmSealed sealed =
        ccmEncrypt(key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
                   knxfw::ByteView(plaintext), 16);
    CHECK_EQ(sealed.ciphertext.size(), plaintext.size());
    CHECK_EQ(sealed.mac.size(), 16u);
    CHECK(!(sealed.ciphertext == plaintext));  // payload is encrypted

    auto opened = ccmVerifyDecrypt(
        key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
        knxfw::ByteView(sealed.ciphertext), knxfw::ByteView(sealed.mac), 16);
    CHECK(opened.has_value());
    CHECK(*opened == plaintext);
}

KNX_TEST(test_ccm_accepts_standard_13_byte_nonce) {
    const Aes128Key key = kTestSessionKey;
    const std::array<Byte, 13> nonce = {
        {0x00, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0xA0,
         0xA1, 0xA2, 0xA3, 0xA4, 0xA5}};
    const ByteVector aad = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    const ByteVector plaintext(24, 0x20);

    const CcmSealed sealed =
        ccmEncrypt(key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
                   knxfw::ByteView(plaintext), 16);
    auto opened = ccmVerifyDecrypt(
        key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
        knxfw::ByteView(sealed.ciphertext), knxfw::ByteView(sealed.mac), 16);
    CHECK(opened.has_value());
    CHECK(*opened == plaintext);
}

KNX_TEST(test_ccm_rfc3610_packet_vector_1) {
    // Authoritative RFC 3610 Packet Vector #1 (AES-128-CCM, M=8, L=2,
    // 13-octet nonce). Expected ciphertext/MAC were cross-checked against
    // the reference vector and an independent OpenSSL CCM implementation.
    const Aes128Key key = {{0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
                            0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF}};
    const std::array<Byte, 13> nonce = {
        {0x00, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0xA0,
         0xA1, 0xA2, 0xA3, 0xA4, 0xA5}};
    const ByteVector aad = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    const ByteVector plaintext = {
        0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E};
    const ByteVector expectedCiphertext = {
        0x58, 0x8C, 0x97, 0x9A, 0x61, 0xC6, 0x63, 0xD2,
        0xF0, 0x66, 0xD0, 0xC2, 0xC0, 0xF9, 0x89, 0x80,
        0x6D, 0x5F, 0x6B, 0x61, 0xDA, 0xC3, 0x84};
    const ByteVector expectedMac = {0x17, 0xE8, 0xD1, 0x2C,
                                    0xFD, 0xF9, 0x26, 0xE0};

    const CcmSealed sealed =
        ccmEncrypt(key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
                   knxfw::ByteView(plaintext), 8);
    CHECK(sealed.ciphertext == expectedCiphertext);
    CHECK(sealed.mac == expectedMac);

    auto opened = ccmVerifyDecrypt(
        key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
        knxfw::ByteView(sealed.ciphertext), knxfw::ByteView(sealed.mac), 8);
    CHECK(opened.has_value());
    CHECK(*opened == plaintext);
}

KNX_TEST(test_ccm_detects_aad_cipher_and_mac_tampering) {
    const Aes128Key key = kTestSessionKey;
    const std::array<Byte, 14> nonce{{0x10, 0x20, 0x30, 0x40, 0x50, 0x60,
                                       0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0,
                                       0xD0, 0xE0}};
    const ByteVector aad(22, 0x11);
    const ByteVector plaintext = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE};
    const CcmSealed sealed =
        ccmEncrypt(key, knxfw::ByteView(nonce), knxfw::ByteView(aad),
                   knxfw::ByteView(plaintext), 16);

    // Tampered AAD.
    ByteVector badAad = aad;
    badAad[3] ^= 0x01;
    CHECK(!ccmVerifyDecrypt(key, knxfw::ByteView(nonce),
                            knxfw::ByteView(badAad),
                            knxfw::ByteView(sealed.ciphertext),
                            knxfw::ByteView(sealed.mac), 16)
               .has_value());

    // Tampered ciphertext.
    ByteVector badCipher = sealed.ciphertext;
    badCipher[0] ^= 0x80;
    CHECK(!ccmVerifyDecrypt(key, knxfw::ByteView(nonce),
                            knxfw::ByteView(aad),
                            knxfw::ByteView(badCipher),
                            knxfw::ByteView(sealed.mac), 16)
               .has_value());

    // Tampered MAC.
    ByteVector badMac = sealed.mac;
    badMac[15] ^= 0xFF;
    CHECK(!ccmVerifyDecrypt(key, knxfw::ByteView(nonce),
                            knxfw::ByteView(aad),
                            knxfw::ByteView(sealed.ciphertext),
                            knxfw::ByteView(badMac), 16)
               .has_value());

    // Wrong key.
    const Aes128Key otherKey = {{0x0F, 0x0E, 0x0D, 0x0C, 0x0B, 0x0A, 0x09,
                                  0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02,
                                  0x01, 0x00}};
    CHECK(!ccmVerifyDecrypt(otherKey, knxfw::ByteView(nonce),
                            knxfw::ByteView(aad),
                            knxfw::ByteView(sealed.ciphertext),
                            knxfw::ByteView(sealed.mac), 16)
               .has_value());
}

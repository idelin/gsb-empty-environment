#include "test_framework.hpp"
#include "wapi/modes.hpp"
#include "wapi/sm4.hpp"

using namespace wapi;
using wapi_test::bytesToHex;
using wapi_test::hexToBytes;

WAPI_TEST(sm4_national_kat_and_roundtrip) {
    const auto key = hexToBytes("0123456789ABCDEFFEDCBA9876543210");
    const auto pt = hexToBytes("0123456789ABCDEFFEDCBA9876543210");

    Sm4 cipher;
    CHECK_STATUS(cipher.setKey(key.data(), key.size()), Status::kOk);

    uint8_t ct[16], back[16];
    CHECK_STATUS(cipher.encryptBlock(pt.data(), ct), Status::kOk);
    CHECK_EQ(bytesToHex(std::vector<uint8_t>(ct, ct + 16)),
             std::string("681EDF34D206965E86B3E94F536E4246"));

    CHECK_STATUS(cipher.decryptBlock(ct, back), Status::kOk);
    CHECK(std::memcmp(back, pt.data(), 16) == 0);
}

WAPI_TEST(sm4_rejects_bad_key_length) {
    Sm4 cipher;
    uint8_t shortKey[8] = {};
    CHECK_STATUS(cipher.setKey(shortKey, sizeof(shortKey)),
                 Status::kInvalidArgument);
}

WAPI_TEST(ofb_is_symmetric_and_streaming) {
    const auto key = hexToBytes("000102030405060708090A0B0C0D0E0F");
    const uint8_t iv[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                            0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
    Sm4 cipher;
    CHECK_STATUS(cipher.setKey(key.data(), key.size()), Status::kOk);

    // Deliberately non-block-multiple length to exercise partial OFB feedback.
    const auto plain = hexToBytes("DEADBEEFCAFEBABE0102030405060708090A");
    std::vector<uint8_t> enc(plain.size()), dec(plain.size());
    CHECK_STATUS(sm4OfbXor(cipher, iv, plain.data(), plain.size(), enc.data()),
                 Status::kOk);
    CHECK(enc != plain);
    CHECK_STATUS(sm4OfbXor(cipher, iv, enc.data(), enc.size(), dec.data()),
                 Status::kOk);
    CHECK(dec == plain);
}

WAPI_TEST(cbc_mac_deterministic_and_sensitive) {
    const auto key = hexToBytes("A0A1A2A3A4A5A6A7A8A9AAABACADAEAF");
    Sm4 cipher;
    CHECK_STATUS(cipher.setKey(key.data(), key.size()), Status::kOk);

    const auto msg1 = hexToBytes("0102030405060708090A0B0C0D0E0F101112");
    const auto msg2 = hexToBytes("0102030405060708090A0B0C0D0E0F101113");

    uint8_t tag1a[16], tag1b[16], tag2[16];
    CHECK_STATUS(sm4CbcMac(cipher, msg1.data(), msg1.size(), tag1a), Status::kOk);
    CHECK_STATUS(sm4CbcMac(cipher, msg1.data(), msg1.size(), tag1b), Status::kOk);
    CHECK_STATUS(sm4CbcMac(cipher, msg2.data(), msg2.size(), tag2), Status::kOk);
    CHECK(constantTimeEqual16(tag1a, tag1b));
    CHECK(!constantTimeEqual16(tag1a, tag2));
}

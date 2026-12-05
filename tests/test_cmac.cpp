#include "test_framework.hpp"

#include "mioty/cmac.hpp"
#include "mioty/common.hpp"

using namespace mioty;

namespace {

std::array<std::uint8_t, 16> keyFromHex(const char* hex) {
    Bytes k = hexToBytes(hex);
    std::array<std::uint8_t, 16> key{};
    for (std::size_t i = 0; i < 16; ++i) key[i] = k[i];
    return key;
}

void checkRfc4493(const char* messageHex, const char* expectedTagHex) {
    const auto key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    Bytes message = hexToBytes(messageHex);
    auto tag = aes128Cmac(key, message.data(), message.size());
    MIOTY_CHECK(bytesToHex(tag.data(), tag.size()) == expectedTagHex);

    Tag32 truncated = truncateCmac32(tag);
    MIOTY_CHECK(bytesToHex(truncated.data(), truncated.size()) ==
               std::string(expectedTagHex).substr(0, 8));
    MIOTY_CHECK(tag32Equal(truncated, aes128CmacTag32(key, message.data(), message.size())));
}

} // namespace

MIOTY_TEST_CASE(crypto_cmac_rfc4493_empty) {
    checkRfc4493("", "bb1d6929e95937287fa37d129b756746");
}

MIOTY_TEST_CASE(crypto_cmac_rfc4493_len16) {
    checkRfc4493("6bc1bee22e409f96e93d7e117393172a",
                 "070a16b46b4d4144f79bdd9dd04a287c");
}

MIOTY_TEST_CASE(crypto_cmac_rfc4493_len40) {
    checkRfc4493("6bc1bee22e409f96e93d7e117393172a"
                 "ae2d8a571e03ac9c9eb76fac45af8e51"
                 "30c81c46a35ce411",
                 "dfa66747de9ae63030ca32611497c827");
}

MIOTY_TEST_CASE(crypto_cmac_rfc4493_len64) {
    checkRfc4493("6bc1bee22e409f96e93d7e117393172a"
                 "ae2d8a571e03ac9c9eb76fac45af8e51"
                 "30c81c46a35ce411e5fbc1191a0a52ef"
                 "f69f2445df4f9b17ad2b417be66c3710",
                 "51f0bebf7e3b9d92fc49741779363cfe");
}

MIOTY_TEST_CASE(crypto_cmac_tag32_detects_tampering) {
    const Bytes key = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const Bytes message = hexToBytes("0102030405060708090a0b0c0d0e0f10");
    Tag32 tag = aes128CmacTag32(key, message);

    Bytes tampered = message;
    tampered[3] ^= 0x01;
    Tag32 other = aes128CmacTag32(key, tampered);
    MIOTY_CHECK(!tag32Equal(tag, other));

    Bytes wrongKey = hexToBytes("ffffffffffffffffffffffffffffffff");
    Tag32 wrong = aes128CmacTag32(wrongKey, message);
    MIOTY_CHECK(!tag32Equal(tag, wrong));

    Tag32 flipped = tag;
    flipped[0] ^= 0x80;
    MIOTY_CHECK(!tag32Equal(tag, flipped));
    MIOTY_CHECK(tag32Equal(tag, tag));
}

#include "test_framework.hpp"

#include <array>
#include <vector>

#include "gpon/aes.hpp"
#include "gpon/secure.hpp"

using namespace gponsec;

static Key128 keyFromHexOrDie(const std::string& hex) {
    Key128 key{};
    GPON_CHECK(parseHexKey(hex, key));
    return key;
}

GPON_TEST(aes128_fips197_known_answer) {
    const Key128 key = keyFromHexOrDie("000102030405060708090a0b0c0d0e0f");
    const std::array<uint8_t, 16> plaintext = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    std::array<uint8_t, 16> ciphertext{};
    Aes aes(key);
    aes.encryptBlock(plaintext.data(), ciphertext.data());
    const std::vector<uint8_t> got(ciphertext.begin(), ciphertext.end());
    GPON_CHECK_HEX_EQ(got, "69c4e0d86a7b0430d8cdb78070b4c55a");
    GPON_CHECK_EQ(aes.rounds(), 10);
}

GPON_TEST(aes256_fips197_known_answer) {
    const std::vector<uint8_t> keyBytes = [] {
        std::vector<uint8_t> key(32);
        for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i);
        return key;
    }();
    const std::array<uint8_t, 16> plaintext = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    std::array<uint8_t, 16> ciphertext{};
    Aes aes(keyBytes.data(), keyBytes.size());
    aes.encryptBlock(plaintext.data(), ciphertext.data());
    const std::vector<uint8_t> got(ciphertext.begin(), ciphertext.end());
    GPON_CHECK_HEX_EQ(got, "8ea2b7ca516745bfeafc49904b496089");
    GPON_CHECK_EQ(aes.rounds(), 14);
}

GPON_TEST(aes192_encrypt_is_deterministic_and_schedule_zeroizes) {
    const std::vector<uint8_t> keyBytes = [] {
        std::vector<uint8_t> key(24);
        for (int i = 0; i < 24; ++i) key[i] = static_cast<uint8_t>(0x10 + i);
        return key;
    }();
    const std::array<uint8_t, 16> block = {1, 2, 3, 4, 5, 6, 7, 8,
                                            9, 10, 11, 12, 13, 14, 15, 16};
    std::array<uint8_t, 16> out1{};
    std::array<uint8_t, 16> out2{};
    Aes aes(keyBytes.data(), keyBytes.size());
    GPON_CHECK_EQ(aes.rounds(), 12);
    aes.encryptBlock(block.data(), out1.data());
    aes.encryptBlock(block.data(), out2.data());
    GPON_CHECK(std::equal(out1.begin(), out1.end(), out2.begin()));
    GPON_CHECK_FALSE(aes.isZeroized());
    aes.zeroize();
    GPON_CHECK_TRUE(aes.isZeroized());
}

GPON_TEST(ctr_matches_nist_sp800_38a_vector) {
    const Key128 key = keyFromHexOrDie("2b7e151628aed2a6abf7158809cf4f3c");
    // Build the counter and plaintext from hex strings safely.
    std::vector<uint8_t> counterBytes;
    GPON_CHECK(parseHexBytes("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", counterBytes));
    std::array<uint8_t, 16> counter{};
    std::copy(counterBytes.begin(), counterBytes.end(), counter.begin());

    std::vector<uint8_t> plaintext;
    GPON_CHECK(parseHexBytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710",
        plaintext));

    const std::vector<uint8_t> ciphertext = aesCtrCrypt(key, counter, plaintext);
    GPON_CHECK_EQ(ciphertext.size(), plaintext.size());
    GPON_CHECK_HEX_EQ(ciphertext,
        "874d6191b620e3261bef6864990db6ce"
        "9806f66b7970fdff8617187bb9fffdff"
        "5ae4df3edbd5d35e5b4f09020db03eab"
        "1e031dda2fbe03d1792170a0f3009cee");

    // CTR is its own inverse.
    const std::vector<uint8_t> recovered = aesCtrCrypt(key, counter, ciphertext);
    GPON_CHECK(std::equal(recovered.begin(), recovered.end(), plaintext.begin()));
}

GPON_TEST(ctr_handles_partial_final_block_and_counter_increment) {
    const Key128 key = keyFromHexOrDie("000102030405060708090a0b0c0d0e0f");
    std::array<uint8_t, 16> counter{};
    for (size_t i = 0; i < 16; ++i) counter[i] = static_cast<uint8_t>(0x10 + i);

    std::vector<uint8_t> plaintext(40);
    for (size_t i = 0; i < plaintext.size(); ++i) plaintext[i] = static_cast<uint8_t>(i * 7 + 1);

    const std::vector<uint8_t> ciphertext = aesCtrCrypt(key, counter, plaintext);
    GPON_CHECK_EQ(ciphertext.size(), 40u);
    const std::vector<uint8_t> recovered = aesCtrCrypt(key, counter, ciphertext);
    GPON_CHECK(std::equal(recovered.begin(), recovered.end(), plaintext.begin()));

    // Counter increment carries across bytes (big-endian).
    std::array<uint8_t, 16> wrap{};
    wrap[15] = 0xFF;
    incrementCounterBlock(wrap);
    GPON_CHECK_EQ(wrap[14], 1);
    GPON_CHECK_EQ(wrap[15], 0);
}

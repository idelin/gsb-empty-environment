#include "test_framework.hpp"

#include "mioty/aes128.hpp"
#include "mioty/common.hpp"

using namespace mioty;

MIOTY_TEST_CASE(crypto_aes128_fips197_appendix_c1) {
    // FIPS-197 Appendix C.1: AES-128 key 000102...0f, plaintext 001122...ff.
    const Bytes key = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const Bytes plain = hexToBytes("00112233445566778899aabbccddeeff");
    const Bytes expected = hexToBytes("69c4e0d86a7b0430d8cdb78070b4c55a");

    Aes128 cipher(key);
    MIOTY_CHECK(cipher.valid());
    std::array<std::uint8_t, 16> in{};
    std::array<std::uint8_t, 16> out{};
    for (int i = 0; i < 16; ++i) in[i] = plain[i];
    cipher.encryptBlock(in.data(), out.data());
    MIOTY_CHECK(bytesToHex(out.data(), 16) == bytesToHex(expected));

    std::array<std::uint8_t, 16> recovered{};
    cipher.decryptBlock(out.data(), recovered.data());
    MIOTY_CHECK(recovered == in);
}

MIOTY_TEST_CASE(crypto_aes128_nist_sp800_38a_ecb_block) {
    // NIST SP 800-38A AES-128 ECB first block.
    const Bytes key = hexToBytes("2b7e151628aed2a6abf7158809cf4f3c");
    const Bytes plain = hexToBytes("6bc1bee22e409f96e93d7e117393172a");
    const Bytes expected = hexToBytes("3ad77bb40d7a3660a89ecaf32466ef97");

    Aes128 cipher(key);
    std::array<std::uint8_t, 16> plainBlock{};
    for (int i = 0; i < 16; ++i) plainBlock[i] = plain[i];
    auto block = cipher.encryptBlock(plainBlock);
    MIOTY_CHECK(bytesToHex(block.data(), 16) == bytesToHex(expected));

    auto decrypted = cipher.decryptBlock(block);
    MIOTY_CHECK(bytesToHex(decrypted.data(), 16) == bytesToHex(plain));
}

MIOTY_TEST_CASE(crypto_aes128_key_length_validation) {
    Aes128 cipher;
    MIOTY_CHECK(!cipher.valid());
    MIOTY_CHECK(cipher.setKey(Bytes(15, 0x01)) == Error::BadKeyLength);
    MIOTY_CHECK(!cipher.valid());
    MIOTY_CHECK(cipher.setKey(Bytes(16, 0x42)) == Error::Ok);
    MIOTY_CHECK(cipher.valid());
}

MIOTY_TEST_CASE(crypto_aes128_random_roundtrip) {
    // Deterministic pseudo-random blocks, encrypt then decrypt must recover.
    Bytes key(16);
    for (int i = 0; i < 16; ++i) key[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0xFF);
    Aes128 cipher(key);
    std::uint32_t seed = 0x12345678u;
    for (int trial = 0; trial < 64; ++trial) {
        std::array<std::uint8_t, 16> block{};
        for (int i = 0; i < 16; ++i) {
            seed = seed * 1103515245u + 12345u;
            block[i] = static_cast<std::uint8_t>(seed >> 16);
        }
        auto encrypted = cipher.encryptBlock(block);
        MIOTY_CHECK(encrypted != block);
        auto recovered = cipher.decryptBlock(encrypted);
        MIOTY_CHECK(recovered == block);
    }
}

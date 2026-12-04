#include "test_framework.hpp"

#include "isa100/aes128.hpp"

using namespace isa100;
using namespace isa100_test;

TEST_CASE(aes128_fips197_known_answer) {
    const auto key = hex16("000102030405060708090a0b0c0d0e0f");
    const Bytes plaintext = hex_decode("00112233445566778899aabbccddeeff");
    const Bytes expected = hex_decode("69c4e0d86a7b0430d8cdb78070b4c55a");

    Aes128 cipher(key);
    std::array<Byte, 16> block{};
    for (int i = 0; i < 16; ++i) block[i] = plaintext[i];

    const auto output = cipher.encrypt_block(block);
    CHECK_EQ(hex_encode(output.data(), output.size()), hex_encode(expected));

    const auto one_shot = aes128_encrypt_block(key, block);
    CHECK_EQ(hex_encode(one_shot.data(), one_shot.size()), hex_encode(expected));
}

TEST_CASE(aes128_sp800_38a_known_answer) {
    const auto key = hex16("2b7e151628aed2a6abf7158809cf4f3c");
    const Bytes plaintext = hex_decode("6bc1bee22e409f96e93d7e117393172a");
    const Bytes expected = hex_decode("3ad77bb40d7a3660a89ecaf32466ef97");

    const auto output = aes128_encrypt_block(key, [&] {
        std::array<Byte, 16> block{};
        for (int i = 0; i < 16; ++i) block[i] = plaintext[i];
        return block;
    }());
    CHECK_EQ(hex_encode(output.data(), output.size()), hex_encode(expected));
}

TEST_CASE(aes128_round_key_schedule_deterministic) {
    const auto key = hex16("000102030405060708090a0b0c0d0e0f");
    const std::array<Byte, 16> block = hex_array<16>("00112233445566778899aabbccddeeff");

    Aes128 first(key);
    Aes128 second(key);
    CHECK_EQ(hex_encode(first.encrypt_block(block).data(), 16),
             hex_encode(second.encrypt_block(block).data(), 16));

    const auto other_key = hex16("ffffffffffffffffffffffffffffffff");
    Aes128 other(other_key);
    CHECK(first.encrypt_block(block) != other.encrypt_block(block));
}

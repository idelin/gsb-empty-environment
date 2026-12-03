#include "test_helpers.hpp"

#include <cstring>

using namespace lorawan11;
using namespace ltest;

TEST_CASE("AES-128 FIPS-197 known answer vector") {
    const Key128 key = keyFromHex("000102030405060708090a0b0c0d0e0f");
    const std::vector<uint8_t> plain =
        fromHex("00112233445566778899aabbccddeeff");
    const Aes128 cipher(key);
    uint8_t out[16];
    cipher.encryptBlock(plain.data(), out);
    CHECK_HEX_EQ(std::vector<uint8_t>(out, out + 16),
                 "69c4e0d86a7b0430d8cdb78070b4c55a");

    // Aliasing in/out must be safe.
    uint8_t aliased[16];
    std::memcpy(aliased, plain.data(), 16);
    cipher.encryptBlock(aliased, aliased);
    CHECK_HEX_EQ(std::vector<uint8_t>(aliased, aliased + 16),
                 "69c4e0d86a7b0430d8cdb78070b4c55a");
}

namespace {

void checkCmac(const std::string& keyHex, const std::string& messageHex,
               const std::string& expectedHex) {
    const Key128 key = keyFromHex(keyHex);
    const std::vector<uint8_t> message = fromHex(messageHex);
    uint8_t mac[16];
    aesCmac(key, message.data(), message.size(), mac);
    CHECK_HEX_EQ(std::vector<uint8_t>(mac, mac + 16), expectedHex);
}

}  // namespace

TEST_CASE("AES-CMAC RFC 4493 vectors (0/16/40 octet messages)") {
    const char* k = "2b7e151628aed2a6abf7158809cf4f3c";

    // len = 0
    checkCmac(k, "", "bb1d6929e95937287fa37d129b756746");

    // len = 16 (one complete block, K1 path)
    checkCmac(k, "6bc1bee22e409f96e93d7e117393172a",
              "070a16b46b4d4144f79bdd9dd04a287c");

    // len = 40 (two full blocks + 8-byte partial, K2 path). The expected
    // value matches RFC 4493 / draft-songlee-aes-cmac test vector.
    checkCmac(k,
              "6bc1bee22e409f96e93d7e117393172a"
              "ae2d8a571e03ac9c9eb76fac45af8e51"
              "30c81c46a35ce411",
              "dfa66747de9ae63030ca32611497c827");
}

TEST_CASE("AES-CMAC is deterministic and key sensitive") {
    const Key128 keyA = keyFromHex("000102030405060708090a0b0c0d0e0f");
    const Key128 keyB = keyFromHex("000102030405060708090a0b0c0d0e10");
    const std::vector<uint8_t> msg = fromHex("0102030405060708");
    uint8_t macA1[16], macA2[16], macB[16];
    aesCmac(keyA, msg.data(), msg.size(), macA1);
    aesCmac(keyA, msg.data(), msg.size(), macA2);
    aesCmac(keyB, msg.data(), msg.size(), macB);
    CHECK(std::memcmp(macA1, macA2, 16) == 0);
    CHECK(std::memcmp(macA1, macB, 16) != 0);
}

TEST_CASE("constantTimeEqual rejects differences without XOR cancellation") {
    const uint8_t equalA[4] = {0xa3, 0x60, 0x62, 0x1c};
    const uint8_t equalB[4] = {0xa3, 0x60, 0x62, 0x1c};
    CHECK(constantTimeEqual(equalA, equalB, 4));

    // Regression vector: per-byte XOR deltas 0x9c,0x8a,0x10,0x06 XOR to 0,
    // which an XOR-accumulator comparison would wrongly accept.
    const uint8_t different[4] = {0x3f, 0xea, 0x72, 0x1a};
    CHECK(!constantTimeEqual(equalA, different, 4));

    // A single differing byte at every position must be detected.
    for (int pos = 0; pos < 4; ++pos) {
        uint8_t mutated[4] = {0x10, 0x20, 0x30, 0x40};
        mutated[pos] ^= 0x01;
        const uint8_t base[4] = {0x10, 0x20, 0x30, 0x40};
        CHECK(!constantTimeEqual(base, mutated, 4));
    }
    CHECK(constantTimeEqual(nullptr, nullptr, 0));
}

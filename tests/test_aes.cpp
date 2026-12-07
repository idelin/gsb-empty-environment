#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace uwb_sts;
using namespace uwb_test;

UWB_TEST_CASE(aes128_fips197_known_answer_vector) {
    const Aes128Key key = hexArray<16>("000102030405060708090a0b0c0d0e0f");
    const AesBlock plaintext = hexArray<16>("00112233445566778899aabbccddeeff");

    const Aes128 cipher(key);
    const AesBlock ciphertext = cipher.encryptBlock(plaintext);

    UWB_CHECK_EQ(hexEncode(ciphertext),
                 std::string("69c4e0d86a7b0430d8cdb78070b4c55a"));

    // Pointer overload must agree with the array overload.
    const AesBlock via_pointer = cipher.encryptBlock(plaintext.data());
    UWB_CHECK(via_pointer == ciphertext);
}

UWB_TEST_CASE(aes128_key_change_avalanches_output) {
    const Aes128Key key = hexArray<16>("000102030405060708090a0b0c0d0e0f");
    Aes128Key other_key = key;
    other_key[0] ^= 0x01;
    const AesBlock block = hexArray<16>("00112233445566778899aabbccddeeff");

    const AesBlock first = Aes128(key).encryptBlock(block);
    const AesBlock second = Aes128(other_key).encryptBlock(block);
    UWB_CHECK(first != second);

    const AesBlock again = Aes128(key).encryptBlock(block);
    UWB_CHECK(again == first);
}

UWB_TEST_CASE(constant_time_compare_semantics) {
    const AesBlock a = hexArray<16>("00112233445566778899aabbccddeeff");
    AesBlock b = a;
    UWB_CHECK(constantTimeEqual(a.data(), b.data(), a.size()));
    b[15] ^= 0x80;
    UWB_CHECK(!constantTimeEqual(a.data(), b.data(), a.size()));

    std::vector<std::uint8_t> x{1, 2, 3};
    std::vector<std::uint8_t> y{1, 2, 3};
    std::vector<std::uint8_t> z{1, 2, 4};
    UWB_CHECK(constantTimeEqual(x, y));
    UWB_CHECK(!constantTimeEqual(x, z));
    UWB_CHECK(!constantTimeEqual(x, std::vector<std::uint8_t>{1, 2}));
}

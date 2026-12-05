#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace gsb;
using namespace gsb_test;

TEST_CASE("crc32c_known_answer_and_streaming") {
    const char* sample = "123456789";
    GSB_CHECK_EQ(
        crc32c(reinterpret_cast<const uint8_t*>(sample), 9), 0xE3069283u);
    GSB_CHECK_EQ(crc32c(nullptr, 0), 0u);

    Crc32C crc;
    crc.update(reinterpret_cast<const uint8_t*>("12345"), 5);
    crc.update(reinterpret_cast<const uint8_t*>("6789"), 4);
    GSB_CHECK_EQ(crc.finalize(), 0xE3069283u);
}

TEST_CASE("sha256_known_answer_vectors") {
    GSB_CHECK_EQ(
        toHex(sha256("")),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    GSB_CHECK_EQ(
        toHex(sha256("abc")),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    GSB_CHECK_EQ(
        toHex(sha256(long_message)),
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST_CASE("sha256_streaming_matches_oneshot_for_multiblock") {
    std::vector<uint8_t> data(137);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<uint8_t>(i * 7 + 3);
    }
    Sha256 hasher;
    hasher.update(data.data(), 40);
    hasher.update(data.data() + 40, data.size() - 40);
    GSB_CHECK_EQ(toHex(hasher.finalize()), toHex(sha256(data)));
}

TEST_CASE("hmac_sha256_rfc4231_vectors") {
    std::vector<uint8_t> key(20, 0x0b);
    const char* message = "Hi There";
    Mac mac = hmacSha256(
        key, std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(message),
                                  reinterpret_cast<const uint8_t*>(message) + 8));
    GSB_CHECK_EQ(
        toHex(mac),
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    Mac mac2 = hmacSha256(reinterpret_cast<const uint8_t*>("Jefe"), 4,
                          reinterpret_cast<const uint8_t*>(
                              "what do ya want for nothing?"),
                          28);
    GSB_CHECK_EQ(
        toHex(mac2),
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST_CASE("constant_time_compare_detects_difference") {
    Mac a{};
    Mac b{};
    GSB_CHECK(constantTimeEquals(a.data(), b.data(), 32));
    b[10] = 0x01;
    GSB_CHECK(!constantTimeEquals(a.data(), b.data(), 32));
}

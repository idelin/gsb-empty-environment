#include <array>
#include <string>

#include "someipsec/hmac_sha256.hpp"
#include "someipsec/sha256.hpp"
#include "test_builders.hpp"
#include "test_framework.hpp"

using namespace someipsec;
using namespace someipsec_test;

namespace {

std::vector<Byte> bytes(const std::string& text) {
    return std::vector<Byte>(text.begin(), text.end());
}

std::vector<Byte> repeated(char value, std::size_t count) {
    return std::vector<Byte>(count, static_cast<Byte>(value));
}

Sha256Digest digestFromHex(const std::string& hex) {
    Sha256Digest digest{};
    for (std::size_t i = 0; i < digest.size(); ++i) {
        const auto nibble = [](char c) -> Byte {
            if (c >= '0' && c <= '9') return static_cast<Byte>(c - '0');
            if (c >= 'a' && c <= 'f')
                return static_cast<Byte>(c - 'a' + 10);
            return static_cast<Byte>(c - 'A' + 10);
        };
        digest[i] = static_cast<Byte>((nibble(hex[i * 2U]) << 4) |
                                      nibble(hex[i * 2U + 1U]));
    }
    return digest;
}

bool digestEquals(const Sha256Digest& digest, const std::string& hex) {
    return digest == digestFromHex(hex);
}

}  // namespace

TEST_CASE(sha256_empty_vector) {
    REQUIRE(digestEquals(
        Sha256::hash(std::vector<Byte>{}),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

TEST_CASE(sha256_abc_vector) {
    REQUIRE(digestEquals(
        Sha256::hash(bytes("abc")),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

TEST_CASE(sha256_long_vector_and_streaming_equivalence) {
    const std::vector<Byte> message = bytes(
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
    const Sha256Digest oneShot = Sha256::hash(message);
    REQUIRE(digestEquals(
        oneShot,
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    Sha256 streaming;
    streaming.update(message.data(), 7U);
    streaming.update(message.data() + 7U, 13U);
    streaming.update(message.data() + 20U, message.size() - 20U);
    REQUIRE(streaming.finish() == oneShot);
}

TEST_CASE(hmac_rfc4231_test_case_one) {
    const HmacKey key = repeated(0x0b, 20U);
    const Sha256Digest tag =
        HmacSha256::compute(key, bytes("Hi There"));
    REQUIRE(digestEquals(
        tag,
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
}

TEST_CASE(hmac_rfc4231_long_key) {
    // RFC 4231 Test Case 6: 131-byte key (> SHA-256 block size).
    const HmacKey key = repeated(0xaa, 131U);
    const Sha256Digest tag = HmacSha256::compute(
        key,
        bytes("Test Using Larger Than Block-Size Key - Hash Key First"));
    REQUIRE(digestEquals(
        tag,
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
}

TEST_CASE(hmac_rfc4231_long_key_and_long_data) {
    // RFC 4231 Test Case 7.
    const HmacKey key = repeated(0xaa, 131U);
    const Sha256Digest tag = HmacSha256::compute(
        key,
        bytes("This is a test using a larger than block-size key and a "
              "larger than block-size data. The key needs to be hashed "
              "before being used by the HMAC algorithm."));
    REQUIRE(digestEquals(
        tag,
        "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"));
}

TEST_CASE(constant_time_comparison_detects_single_bit_change) {
    Sha256Digest left = Sha256::hash(bytes("gateway"));
    Sha256Digest right = left;
    right[17] = static_cast<Byte>(right[17] ^ 0x01U);
    REQUIRE(constantTimeEquals(left.data(), left.data(), left.size()));
    REQUIRE(!constantTimeEquals(left.data(), right.data(), left.size()));
}

int main() {
    return runAll("crypto");
}

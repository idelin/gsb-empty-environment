#include "test_framework.hpp"

#include <array>
#include <string>

#include "rail50159/byte_codec.hpp"
#include "rail50159/crc32.hpp"
#include "rail50159/hmac_sha256.hpp"
#include "rail50159/sha256.hpp"

using namespace rail50159;

namespace {

std::string hexDigest(const std::array<std::uint8_t, 32>& digest) {
    return toHex(digest.data(), digest.size());
}

Bytes repeatedByte(std::uint8_t value, std::size_t count) {
    return Bytes(count, value);
}

}  // namespace

R50159_TEST(sha256_standard_vectors) {
    R50159_CHECK_EQ(hexDigest(Sha256::hash(bytesFromString("").data(), 0)),
                    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const std::string abc = "abc";
    R50159_CHECK_EQ(hexDigest(Sha256::hash(bytesFromString(abc).data(), abc.size())),
                    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const Bytes long_bytes = bytesFromString(long_message);
    R50159_CHECK_EQ(hexDigest(Sha256::hash(long_bytes.data(), long_bytes.size())),
                    "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

R50159_TEST(crc32_standard_check_value) {
    const std::string input = "123456789";
    R50159_CHECK_EQ(Crc32::compute(bytesFromString(input)), 0xCBF43926U);
    R50159_CHECK_EQ(Crc32::compute(reinterpret_cast<const std::uint8_t*>(input.data()),
                                    input.size()),
                     0xCBF43926U);
}

R50159_TEST(hmac_sha256_rfc4231_vectors) {
    const Bytes key = repeatedByte(0x0BU, 20U);
    const Bytes message = bytesFromString("Hi There");
    const auto tag = HmacSha256::authenticate(key, message.data(), message.size());
    R50159_CHECK_EQ(hexDigest(tag),
                    "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    const Bytes simple_key = bytesFromString("key");
    const Bytes fox =
        bytesFromString("The quick brown fox jumps over the lazy dog");
    const auto fox_tag = HmacSha256::authenticate(simple_key, fox.data(), fox.size());
    R50159_CHECK_EQ(hexDigest(fox_tag),
                    "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");

    R50159_CHECK(HmacSha256::verify(key, message.data(), message.size(), tag.data(), tag.size()));
    Bytes mutated_tag(tag.begin(), tag.end());
    mutated_tag[0] ^= 0x01U;
    R50159_CHECK(!HmacSha256::verify(key, message.data(), message.size(), mutated_tag.data(),
                                     mutated_tag.size()));
}

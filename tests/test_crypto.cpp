#include "test_framework.hpp"

#include <cstring>

#include "shim6/hmac.hpp"
#include "shim6/sha256.hpp"

using namespace shim6;
using namespace shim6test;

SHIM_TEST(sha256_known_vectors) {
    SHIM_CHECK_EQ(toHex(Sha256::hash(Bytes{})),
                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    Bytes abc = fromHex("616263");
    SHIM_CHECK_EQ(toHex(Sha256::hash(abc)),
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const char* long_text =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const std::uint8_t* long_bytes =
        reinterpret_cast<const std::uint8_t*>(long_text);
    Bytes long_message(long_bytes, long_bytes + std::strlen(long_text));
    SHIM_CHECK_EQ(toHex(Sha256::hash(long_message)),
                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

SHIM_TEST(hmac_sha256_rfc4231_vector) {
    Bytes key(20, 0x0b);
    Bytes message = fromHex("4869205468657265");
    Sha256Digest mac = hmacSha256(key, message);
    SHIM_CHECK_EQ(toHex(mac.data(), mac.size()),
                  "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
}

SHIM_TEST(hmac_key_rotation_and_constant_time_compare) {
    Bytes key_a = fromHex("00112233445566778899aabbccddeeff");
    Bytes key_b = fromHex("ffeeddccbbaa99887766554433221100");
    Bytes message = fromHex("7368696d36");
    Sha256Digest mac_a = hmacSha256(key_a, message);
    Sha256Digest mac_b = hmacSha256(key_b, message);
    SHIM_CHECK(!constantTimeEqual(mac_a.data(), mac_b.data(), mac_a.size()));
    SHIM_CHECK(constantTimeEqual(mac_a.data(), mac_a.data(), mac_a.size()));

    Sha256 hasher;
    hasher.update(message);
    Sha256Digest streamed = hasher.finalize();
    Sha256Digest one_shot = Sha256::hash(message);
    SHIM_CHECK(constantTimeEqual(streamed.data(), one_shot.data(), streamed.size()));
}

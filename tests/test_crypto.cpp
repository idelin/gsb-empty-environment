#include "test_framework.hpp"

#include "eigrpsec/sha256.hpp"

#include <string>
#include <vector>

using namespace eigrpsec;

EIGRP_TEST_CASE(sha256_known_answer_vectors) {
    CHECK_EQ(toHex(Sha256::hash(std::string(""))),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    CHECK_EQ(toHex(Sha256::hash(std::string("abc"))),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const std::string twoBlock =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(toHex(Sha256::hash(twoBlock)),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    const std::vector<uint8_t> millionA(1'000'000, 'a');
    CHECK_EQ(toHex(Sha256::hash(millionA)),
             std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

EIGRP_TEST_CASE(sha256_streaming_matches_one_shot) {
    const std::string message = "The quick brown fox jumps over the lazy dog";
    Sha256 hasher;
    hasher.update(message.substr(0, 10));
    hasher.update(reinterpret_cast<const uint8_t*>(message.data() + 10),
                  message.size() - 10);
    const Sha256Digest streamed = hasher.finalize();
    CHECK(constantTimeEqual(streamed, Sha256::hash(message)));
}

EIGRP_TEST_CASE(hmac_sha256_rfc4231_vectors) {
    // Case 1: key = 0x0b repeated 20, data = "Hi There".
    const std::vector<uint8_t> key1(20, 0x0b);
    const std::vector<uint8_t> data1(reinterpret_cast<const uint8_t*>("Hi There"),
                                     reinterpret_cast<const uint8_t*>("Hi There") + 8);
    CHECK_EQ(toHex(hmacSha256(key1, data1)),
             std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    // Case 2: key = "Jefe", data = "what do ya want for nothing?".
    const std::vector<uint8_t> key2 = fromHex("4a656665"); // "Jefe"
    const std::string text2 = "what do ya want for nothing?";
    const std::vector<uint8_t> data2(reinterpret_cast<const uint8_t*>(text2.data()),
                                     reinterpret_cast<const uint8_t*>(text2.data()) + text2.size());
    CHECK_EQ(toHex(hmacSha256(key2, data2)),
             std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));

    // Case 3: key = 0xaa repeated 20, data = 0xdd repeated 50.
    const std::vector<uint8_t> key3(20, 0xaa);
    const std::vector<uint8_t> data3(50, 0xdd);
    CHECK_EQ(toHex(hmacSha256(key3, data3)),
             std::string("773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));
}

EIGRP_TEST_CASE(hmac_long_key_is_hashed) {
    // Key longer than the 64-byte HMAC block is reduced with SHA-256.
    const std::vector<uint8_t> longKey(131, 0xaa);
    const std::string text = "Test Using Larger Than Block-Size Key - Hash Key First";
    const std::vector<uint8_t> message(reinterpret_cast<const uint8_t*>(text.data()),
                                      reinterpret_cast<const uint8_t*>(text.data()) + text.size());
    const Sha256Digest mac = hmacSha256(longKey, message);
    CHECK_EQ(mac.size(), 32u);
    // Determinism and sensitivity to key changes.
    CHECK(constantTimeEqual(mac, hmacSha256(longKey, message)));
    std::vector<uint8_t> otherKey = longKey;
    otherKey[130] ^= 0x01;
    CHECK(!constantTimeEqual(mac, hmacSha256(otherKey, message)));
}

EIGRP_TEST_CASE(constant_time_compare_and_hex) {
    const Sha256Digest a = Sha256::hash(std::string("a"));
    const Sha256Digest b = Sha256::hash(std::string("a"));
    const Sha256Digest c = Sha256::hash(std::string("b"));
    CHECK(constantTimeEqual(a, b));
    CHECK(!constantTimeEqual(a, c));
    CHECK_EQ(toHex(a), toHex(fromHex(toHex(a))));
    bool threw = false;
    try {
        (void)fromHex("abc");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

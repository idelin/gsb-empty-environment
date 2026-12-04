#include "pana_test.hpp"

#include "pana/sha256.hpp"

using namespace pana;

namespace {

Bytes hexBytes(const std::string& hex) { return fromHex(hex); }

Bytes repeatByte(Byte value, std::size_t count) { return Bytes(count, value); }

}  // namespace

PANA_TEST(sha256_nist_empty) {
    PANA_CHECK_EQ(toHex(sha256(Bytes{})),
                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

PANA_TEST(sha256_nist_abc) {
    const Bytes input = {'a', 'b', 'c'};
    PANA_CHECK_EQ(toHex(sha256(input)),
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

PANA_TEST(sha256_nist_two_block) {
    const std::string message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    PANA_CHECK_EQ(toHex(sha256(Bytes(message.begin(), message.end()))),
                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

PANA_TEST(sha256_streaming_matches_one_shot) {
    const std::string message(1000, 'x');
    Sha256 hasher;
    for (std::size_t i = 0; i < message.size(); i += 37) {
        hasher.update(reinterpret_cast<const Byte*>(message.data() + i),
                      std::min<std::size_t>(37, message.size() - i));
    }
    auto streamed = hasher.finalize();
    const Bytes oneShot = sha256(Bytes(message.begin(), message.end()));
    PANA_CHECK(constantTimeEqual(Bytes(streamed.begin(), streamed.end()), oneShot));
}

PANA_TEST(hmac_sha256_rfc4231_case1) {
    const Bytes key = repeatByte(0x0b, 20);
    const Bytes data = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
    PANA_CHECK_EQ(toHex(hmacSha256(key, data)),
                  "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
}

PANA_TEST(hmac_sha256_rfc4231_case2) {
    const Bytes key = {'J', 'e', 'f', 'e'};
    const std::string text = "what do ya want for nothing?";
    const Bytes data(text.begin(), text.end());
    PANA_CHECK_EQ(toHex(hmacSha256(key, data)),
                  "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

PANA_TEST(hmac_key_longer_than_block_is_hashed) {
    const Bytes longKey = repeatByte(0x01, 100);
    const Bytes data = {'a', 'b', 'c'};
    // Independent expectation: HMAC with key=SHA256(longKey) padded to 64.
    Bytes hashedKey = sha256(longKey);
    hashedKey.resize(64, 0x00);
    const Bytes expected = hmacSha256(hashedKey, data);
    PANA_CHECK(constantTimeEqual(hmacSha256(longKey, data), expected));
}

PANA_TEST(prf_plus_single_block_matches_hmac_counter_one) {
    const Bytes key = hexBytes("0102030405060708090a0b0c0d0e0f10");
    const Bytes seed = hexBytes("aabbccdd00112233");
    Bytes expectedInput = seed;
    expectedInput.push_back(0x01);
    const Bytes expected = hmacSha256(key, expectedInput);
    const Bytes actual = prfPlusHmacSha256(key, seed, 32);
    PANA_CHECK(constantTimeEqual(actual, expected));
    PANA_CHECK_EQ(actual.size(), 32u);
}

PANA_TEST(prf_plus_chain_extends_correctly) {
    const Bytes key = repeatByte(0x2a, 32);
    const Bytes seed = {'s', 'e', 'e', 'd'};
    const Bytes t1 = hmacSha256(key, [&] {
        Bytes in = seed;
        in.push_back(0x01);
        return in;
    }());
    Bytes t2Input = t1;
    t2Input.insert(t2Input.end(), seed.begin(), seed.end());
    t2Input.push_back(0x02);
    const Bytes t2 = hmacSha256(key, t2Input);

    const Bytes out64 = prfPlusHmacSha256(key, seed, 64);
    PANA_CHECK_EQ(out64.size(), 64u);
    PANA_CHECK(constantTimeEqual(Bytes(out64.begin(), out64.begin() + 32), t1));
    PANA_CHECK(constantTimeEqual(Bytes(out64.begin() + 32, out64.end()), t2));

    // Truncation to arbitrary length is stable and prefix-consistent.
    const Bytes out17 = prfPlusHmacSha256(key, seed, 17);
    PANA_CHECK_EQ(out17.size(), 17u);
    PANA_CHECK(constantTimeEqual(Bytes(out64.begin(), out64.begin() + 17), out17));
}

PANA_TEST(prf_plus_different_seed_or_key_differs) {
    const Bytes key = repeatByte(0x01, 32);
    const Bytes seed1 = {'a'};
    const Bytes seed2 = {'b'};
    PANA_CHECK(!constantTimeEqual(prfPlusHmacSha256(key, seed1, 32),
                                  prfPlusHmacSha256(key, seed2, 32)));
    PANA_CHECK(!constantTimeEqual(prfPlusHmacSha256(repeatByte(0x02, 32), seed1, 32),
                                  prfPlusHmacSha256(key, seed1, 32)));
}

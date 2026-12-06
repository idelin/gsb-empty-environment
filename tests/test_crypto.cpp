#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "hdcp23/aes128.hpp"
#include "hdcp23/hmac.hpp"
#include "hdcp23/sha256.hpp"

using namespace hdcp23;
using namespace hdcp23_test;

HDCP_TEST(sha256_known_vectors) {
    CHECK_EQ(sha256(ByteVector{}),
             hex_array<32>("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(sha256(ByteVector{'a', 'b', 'c'}),
             hex_array<32>("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const ByteVector long_message =
        hex_bytes("6162636462636465636465666465666765666768666768696768696a68696a6b696a6b6c"
                  "6a6b6c6d6b6c6d6e6c6d6e6f6d6e6f706e6f7071");
    CHECK_EQ(sha256(long_message),
             hex_array<32>("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    Sha256 hasher;
    hasher.update(ByteVector{'a', 'b'});
    hasher.update(ByteVector{'c'});
    CHECK_EQ(hasher.finalize(), sha256(ByteVector{'a', 'b', 'c'}));
}

HDCP_TEST(hmac_sha256_rfc4231_vector) {
    const ByteVector key(20, 0x0b);
    const ByteVector message{'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
    CHECK_EQ(hmac_sha256(key, message),
             hex_array<32>("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const ByteVector short_key = as_bytes("Jefe");
    const ByteVector data = as_bytes("what do ya want for nothing?");
    CHECK_EQ(hmac_sha256(short_key, data),
             hex_array<32>("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
}

HDCP_TEST(aes128_block_fips_vector) {
    const Aes128Key key = hex_array<16>("000102030405060708090a0b0c0d0e0f");
    const AesBlock plaintext = hex_array<16>("00112233445566778899aabbccddeeff");
    const AesBlock expected = hex_array<16>("69c4e0d86a7b0430d8cdb78070b4c55a");
    Aes128 cipher(key);
    CHECK_EQ(cipher.encrypt_block(plaintext), expected);
}

HDCP_TEST(aes128_ctr_nist_vector_and_roundtrip) {
    const Aes128Key key = hex_array<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const AesBlock counter = hex_array<16>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const ByteVector plaintext =
        hex_bytes("6bc1bee22e409f96e93d7e117393172a"
                  "ae2d8a571e03ac9c9eb76fac45af8e51"
                  "30c81c46a35ce411e5fbc1191a0a52ef"
                  "f69f2445df4f9b17ad2b417be66c3710");
    const ByteVector expected =
        hex_bytes("874d6191b620e3261bef6864990db6ce"
                  "9806f66b7970fdff8617187bb9fffdff"
                  "5ae4df3edbd5d35e5b4f09020db03eab"
                  "1e031dda2fbe03d1792170a0f3009cee");
    const ByteVector ciphertext = aes128_ctr(key, counter, plaintext);
    CHECK_EQ(ciphertext, expected);

    const AesBlock roundtrip_counter = hex_array<16>("000102030405060708090a0b0c0d0e0f");
    const ByteVector message(100, 0x5a);
    const ByteVector encrypted = aes128_ctr(key, roundtrip_counter, message);
    CHECK(encrypted != message);
    const ByteVector decrypted = aes128_ctr(key, roundtrip_counter, encrypted);
    CHECK_EQ(decrypted, message);
}

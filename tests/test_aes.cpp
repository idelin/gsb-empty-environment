#include "test_support.hpp"

#include "p25_security/aes.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace p25test {

using namespace p25sec;

void run_aes_tests() {
    const Aes128Key key128 = key128_hex("000102030405060708090a0b0c0d0e0f");
    const AesBlock plain128 = to_array<16>(
        p25sec::hex_decode("00112233445566778899aabbccddeeff"));
    const AesCore aes128(key128.data(), key128.size());
    P25_CHECK_EQ(aes128.round_count(), 10);
    P25_CHECK_BYTES(aes128.encrypt_block(plain128),
                    "69c4e0d86a7b0430d8cdb78070b4c55a");

    const Aes256Key key256 = key256_hex(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const AesBlock plain256 = plain128;
    const AesCore aes256(key256.data(), key256.size());
    P25_CHECK_EQ(aes256.round_count(), 14);
    P25_CHECK_BYTES(aes256.encrypt_block(plain256),
                    "8ea2b7ca516745bfeafc49904b496089");

    const Aes128Key cbc_key = key128_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const p25sec::Bytes cbc_block = p25sec::hex_decode("6bc1bee22e409f96e93d7e117393172a");
    P25_CHECK_BYTES(p25sec::aes128_cbc_mac(cbc_key, cbc_block),
                    "3ad77bb40d7a3660a89ecaf32466ef97");

    const p25sec::Bytes two_blocks(32, 0x5A);
    p25sec::AesBlock mac{};
    const AesCore cbc_cipher(cbc_key.data(), cbc_key.size());
    for (std::size_t offset = 0; offset < two_blocks.size(); offset += 16) {
        AesBlock chained{};
        for (std::size_t index = 0; index < 16; ++index) {
            chained[index] = static_cast<p25sec::Byte>(mac[index] ^ two_blocks[offset + index]);
        }
        mac = cbc_cipher.encrypt_block(chained);
    }
    P25_CHECK_BYTES(p25sec::aes128_cbc_mac(cbc_key, two_blocks),
                    p25sec::hex_encode(mac));

    const Mi mi = mi_hex("010203040506070809");
    const AesBlock iv = p25sec::mi_to_iv(mi);
    P25_CHECK_BYTES(p25sec::Bytes(iv.begin(), iv.end()),
                    "01020304050607080900000000000000");

    const p25sec::Bytes plaintext = p25sec::hex_decode(
        "5032352d4145532d4f46422d746573742d7061796c6f61642d30313233");
    const p25sec::Bytes encrypted = p25sec::aes256_ofb_crypt(key256, mi, plaintext);
    const p25sec::Bytes decrypted = p25sec::aes256_ofb_crypt(key256, mi, encrypted);
    P25_CHECK(decrypted == plaintext);
    P25_CHECK(encrypted != plaintext);

    AesBlock feedback = iv;
    feedback = aes256.encrypt_block(feedback);
    p25sec::Bytes expected_keystream;
    while (expected_keystream.size() < plaintext.size()) {
        feedback = aes256.encrypt_block(feedback);
        const std::size_t take = std::min<std::size_t>(16, plaintext.size() - expected_keystream.size());
        expected_keystream.insert(expected_keystream.end(), feedback.begin(),
                                 feedback.begin() + static_cast<std::ptrdiff_t>(take));
    }
    p25sec::Bytes expected_ciphertext(plaintext.size());
    for (std::size_t index = 0; index < plaintext.size(); ++index) {
        expected_ciphertext[index] = static_cast<p25sec::Byte>(plaintext[index] ^ expected_keystream[index]);
    }
    P25_CHECK(encrypted == expected_ciphertext);

    p25sec::Aes256OfbStream standard_stream(key256, mi, 0);
    const p25sec::Bytes standard_ks = standard_stream.generate_keystream(16);
    const AesBlock first_standard = aes256.encrypt_block(iv);
    P25_CHECK_BYTES(standard_ks, p25sec::hex_encode(first_standard));

    p25sec::Aes256OfbStream chunked_stream(key256, mi, 1);
    const p25sec::Bytes chunk_one = chunked_stream.generate_keystream(7);
    const p25sec::Bytes chunk_two = chunked_stream.generate_keystream(9);
    p25sec::Aes256OfbStream full_stream(key256, mi, 1);
    const p25sec::Bytes full_keystream = full_stream.generate_keystream(16);
    p25sec::Bytes chunked_keystream = chunk_one;
    chunked_keystream.insert(chunked_keystream.end(), chunk_two.begin(), chunk_two.end());
    P25_CHECK(chunked_keystream == p25sec::Bytes(full_keystream.begin(), full_keystream.begin() + 16));

    const Mi other_mi = mi_hex("090807060504030201");
    P25_CHECK(p25sec::aes256_ofb_crypt(key256, other_mi, plaintext) != encrypted);
}

} // namespace p25test

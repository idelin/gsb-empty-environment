#include <algorithm>
#include <array>
#include <vector>

#include "calypso/crypto.hpp"

#include "test_framework.hpp"

using namespace calypso;

namespace {

Key16 keyFromHex(const std::string& hex) {
    const Bytes bytes = hexDecode(hex);
    CHECK_EQ(bytes.size(), 16U);
    Key16 key{};
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return key;
}

AesBlock blockFromHex(const std::string& hex) {
    const Bytes bytes = hexDecode(hex);
    CHECK_EQ(bytes.size(), 16U);
    AesBlock block{};
    std::copy(bytes.begin(), bytes.end(), block.begin());
    return block;
}

Bytes bytesFromHex(const std::string& hex) {
    return hexDecode(hex);
}

}  // namespace

TEST(aes128_fips197_known_answer) {
    const Key16 key = keyFromHex("000102030405060708090a0b0c0d0e0f");
    const AesBlock plaintext = blockFromHex("00112233445566778899aabbccddeeff");
    const AesBlock expected = blockFromHex("69c4e0d86a7b0430d8cdb78070b4c55a");

    Aes128 cipher(key);
    const AesBlock encrypted = cipher.encryptBlock(plaintext);
    CHECK(constantTimeEqual(encrypted, expected));

    const AesBlock decrypted = cipher.decryptBlock(expected);
    CHECK(constantTimeEqual(decrypted, plaintext));
}

TEST(aes128_decrypt_roundtrip_random_blocks) {
    const Key16 key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    Aes128 cipher(key);
    for (std::uint8_t seed = 0; seed < 32; ++seed) {
        AesBlock block{};
        for (std::size_t i = 0; i < block.size(); ++i) block[i] = static_cast<Byte>(seed * 31 + i * 7);
        const AesBlock roundtrip = cipher.decryptBlock(cipher.encryptBlock(block));
        CHECK(constantTimeEqual(roundtrip, block));
    }
}

TEST(iso7816_80_padding_roundtrip_and_marker) {
    for (std::size_t length = 0; length <= 33; ++length) {
        Bytes input(length);
        for (std::size_t i = 0; i < length; ++i) input[i] = static_cast<Byte>(i + 1);

        const Bytes padded = padIso7816Zero80(input);
        CHECK_EQ(padded.size() % 16, 0U);
        CHECK(padded.size() >= input.size() + 1);

        std::size_t marker = input.size();
        CHECK_EQ(padded[marker], 0x80);
        for (std::size_t i = marker + 1; i < padded.size(); ++i) CHECK_EQ(padded[i], 0x00);

        const Bytes unpadded = unpadIso7816Zero80(padded);
        CHECK_EQ(unpadded, input);
    }

    CHECK_THROWS_CODE(unpadIso7816Zero80(Bytes{0x01, 0x02, 0x03}), ErrorCode::InvalidPadding);
    CHECK_THROWS_CODE(unpadIso7816Zero80(Bytes(32, 0x00)), ErrorCode::InvalidPadding);
}

TEST(aes_cbc_padding_roundtrip) {
    const Key16 key = keyFromHex("0123456789abcdef0123456789abcdef");
    const AesBlock iv = blockFromHex("000102030405060708090a0b0c0d0e0f");

    for (std::size_t length = 0; length <= 40; ++length) {
        Bytes plaintext(length);
        for (std::size_t i = 0; i < length; ++i) plaintext[i] = static_cast<Byte>(length * 17 + i);

        const Bytes ciphertext = aesCbcEncrypt(key, iv, plaintext, true);
        CHECK_EQ(ciphertext.size() % 16, 0U);
        const Bytes recovered = aesCbcDecrypt(key, iv, ciphertext, true);
        CHECK_EQ(recovered, plaintext);
    }
}

TEST(aes_cbc_known_vector) {
    const Key16 key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    const AesBlock iv = blockFromHex("000102030405060708090a0b0c0d0e0f");
    const Bytes plaintext = bytesFromHex("6bc1bee22e409f96e93d7e117393172a");
    const Bytes expected = bytesFromHex("7649abac8119b246cee98e9b12e9197d");
    const Bytes ciphertext = aesCbcEncrypt(key, iv, plaintext, false);
    CHECK_EQ(ciphertext, expected);
    const Bytes decrypted = aesCbcDecrypt(key, iv, ciphertext, false);
    CHECK_EQ(decrypted, plaintext);
}

TEST(cmac_rfc4493_known_answers) {
    const Key16 key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");

    const Key16 empty_mac = aesCmac(key, Bytes{});
    CHECK(constantTimeEqual(empty_mac, keyFromHex("bb1d6929e95937287fa37d129b756746")));

    const Bytes block_message = bytesFromHex("6bc1bee22e409f96e93d7e117393172a");
    const Key16 block_mac = aesCmac(key, block_message);
    CHECK(constantTimeEqual(block_mac, keyFromHex("070a16b46b4d4144f79bdd9dd04a287c")));

    const Bytes long_message = bytesFromHex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    const Key16 long_mac = aesCmac(key, long_message);
    CHECK(constantTimeEqual(long_mac, keyFromHex("dfa66747de9ae63030ca32611497c827")));
}

TEST(cmac_streaming_matches_one_shot) {
    const Key16 key = keyFromHex("00112233445566778899aabbccddeeff");
    for (std::size_t length = 0; length <= 65; ++length) {
        Bytes message(length);
        for (std::size_t i = 0; i < length; ++i) message[i] = static_cast<Byte>(i * 13 + length);

        const Key16 one_shot = AesCmac::mac(key, message);
        AesCmac streaming(key);
        for (std::size_t chunk = 0; chunk < length; chunk += 3) {
            const std::size_t size = std::min<std::size_t>(3, length - chunk);
            streaming.update(message.data() + chunk, size);
        }
        const Key16 streamed = streaming.finalize();
        CHECK(constantTimeEqual(streamed, one_shot));
    }
}

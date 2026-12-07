#include "test_framework.hpp"

#include "seos/seos.hpp"

using namespace seos;

namespace {

Bytes h(const std::string& hex) { return hexDecode(hex); }

}  // namespace

SEOS_TEST(aes128_fips197_known_answer_and_inverse) {
    const Bytes key = h("000102030405060708090a0b0c0d0e0f");
    const Bytes plaintext = h("00112233445566778899aabbccddeeff");
    Aes128 aes(key);

    Bytes ciphertext(16);
    aes.encryptBlock(plaintext.data(), ciphertext.data());
    CHECK_EQ(hexEncode(ciphertext), "69c4e0d86a7b0430d8cdb78070b4c55a");

    Bytes directDecrypted(16);
    aes.decryptBlock(h("69c4e0d86a7b0430d8cdb78070b4c55a").data(),
                     directDecrypted.data());
    CHECK(constantTimeEqual(directDecrypted, plaintext));

    Bytes recovered(16);
    aes.decryptBlock(ciphertext.data(), recovered.data());
    CHECK(constantTimeEqual(recovered, plaintext));

    // 错误长度密钥必须抛出，而不是静默使用。
    CHECK_THROWS(Aes128(Bytes(15, 0x00)));
    CHECK_THROWS(Aes128(Bytes(17, 0x00)));
}

SEOS_TEST(aes_cbc_sp800_38a_vector_and_roundtrip) {
    const Bytes key = h("2b7e151628aed2a6abf7158809cf4f3c");
    const Bytes iv = h("000102030405060708090a0b0c0d0e0f");
    const Bytes block1 = h("6bc1bee22e409f96e93d7e117393172a");
    Aes128 aes(key);

    const Bytes cipher1 = aesCbcEncryptBlocks(aes, iv.data(), block1);
    CHECK_EQ(hexEncode(cipher1), "7649abac8119b246cee98e9b12e9197d");

    const Bytes decrypted = aesCbcDecryptBlocks(aes, iv.data(), cipher1);
    CHECK(constantTimeEqual(decrypted, block1));

    // 多块链式往返，覆盖 CBC 链接。
    const Bytes multi = h(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef");
    const Bytes multiCt = aesCbcEncryptBlocks(aes, iv.data(), multi);
    CHECK_EQ(multiCt.size(), multi.size());
    const Bytes multiPt = aesCbcDecryptBlocks(aes, iv.data(), multiCt);
    CHECK(constantTimeEqual(multiPt, multi));

    CHECK_THROWS(aesCbcEncryptBlocks(aes, iv.data(), Bytes(15, 0x00)));
    CHECK_THROWS(aesCbcDecryptBlocks(aes, iv.data(), Bytes{}));
}

SEOS_TEST(aes128_cmac_rfc4493_vectors) {
    const Bytes key = h("2b7e151628aed2a6abf7158809cf4f3c");
    const Aes128 aes(key);

    CHECK_EQ(hexEncode(aesCmac(aes, Bytes{})),
             "bb1d6929e95937287fa37d129b756746");
    CHECK_EQ(hexEncode(aesCmac(key, h("6bc1bee22e409f96e93d7e117393172a"))),
             "070a16b46b4d4144f79bdd9dd04a287c");
    CHECK_EQ(hexEncode(aesCmac(aes, h(
                 "6bc1bee22e409f96e93d7e117393172a"
                 "ae2d8a571e03ac9c9eb76fac45af8e51"
                 "30c81c46a35ce411"))),
             "dfa66747de9ae63030ca32611497c827");
    CHECK_EQ(hexEncode(aesCmac(aes, h(
                 "6bc1bee22e409f96e93d7e117393172a"
                 "ae2d8a571e03ac9c9eb76fac45af8e51"
                 "30c81c46a35ce411e5fbc1191a0a52ef"
                 "f69f2445df4f9b17ad2b417be66c3710"))),
             "51f0bebf7e3b9d92fc49741779363cfe");
}

SEOS_TEST(rotate_left128_known_and_inverse_properties) {
    Bytes msb = Bytes(16, 0x00);
    msb[0] = 0x80;
    CHECK_EQ(hexEncode(rotateLeft128(msb, 1)),
             "00000000000000000000000000000001");
    CHECK(constantTimeEqual(rotateLeft128(msb, 128), msb));
    CHECK(constantTimeEqual(rotateLeft128(msb, 0), msb));

    const Bytes sample = h("0123456789abcdef0123456789abcdef");
    for (unsigned shift : {1U, 7U, 23U, 47U, 64U, 100U}) {
        Bytes rotated = rotateLeft128(sample, shift);
        Bytes restored = rotateLeft128(rotated, 128 - (shift % 128));
        CHECK(constantTimeEqual(restored, sample));
        CHECK(rotated.size() == 16);
    }
    CHECK_THROWS(rotateLeft128(Bytes(15, 0x00), 3));
}

SEOS_TEST(iso7816_4_padding_roundtrip_and_rejection) {
    // 15 字节明文填充后恰好 16 字节：末字节为 0x80。
    const Bytes fifteen = h("000102030405060708090a0b0c0d0e");
    const Bytes padded15 = iso7816Pad(fifteen);
    CHECK_EQ(hexEncode(padded15), "000102030405060708090a0b0c0d0e80");

    // 16 字节对齐明文仍追加完整填充块。
    const Bytes sixteen = h("000102030405060708090a0b0c0d0e0f");
    const Bytes padded16 = iso7816Pad(sixteen);
    CHECK_EQ(padded16.size(), 32U);
    CHECK_EQ(hexEncode(sliceBytes(padded16, 16, 16)),
             "80000000000000000000000000000000");

    for (std::size_t length = 0; length <= 64; ++length) {
        Bytes plain(length);
        for (std::size_t i = 0; i < length; ++i) plain[i] = static_cast<std::uint8_t>(i + 1);
        Bytes padded = iso7816Pad(plain);
        CHECK((padded.size() % 16) == 0);
        CHECK(padded.size() >= plain.size() + 1);
        Bytes recovered;
        CHECK(iso7816Unpad(padded, recovered));
        CHECK(constantTimeEqual(recovered, plain));
    }

    Bytes invalid(32, 0x00);  // 没有任何 0x80 标记
    Bytes out;
    CHECK(!iso7816Unpad(invalid, out));

    Bytes badMarker = h("00000000000000000000000000000000"
                        "0000000000000000000000000000007f");
    CHECK(!iso7816Unpad(badMarker, out));
    CHECK(!iso7816Unpad(Bytes{}, out));
    CHECK(!iso7816Unpad(Bytes(17, 0x80), out));
}

SEOS_TEST(byte_codecs_and_constant_time_compare) {
    CHECK_EQ(hexEncode(hexDecode("DeadBeef")), "deadbeef");
    CHECK_THROWS(hexDecode("abc"));
    CHECK_THROWS(hexDecode("zz"));

    const Bytes a = h("0102030405060708090a0b0c0d0e0f10");
    const Bytes b = h("0102030405060708090a0b0c0d0e0f10");
    const Bytes c = h("0102030405060708090a0b0c0d0e0f11");
    CHECK(constantTimeEqual(a, b));
    CHECK(!constantTimeEqual(a, c));
    CHECK(!constantTimeEqual(a, Bytes(15, 0x01)));

    Bytes wiped = h("aabbccdd");
    secureWipe(wiped);
    CHECK(wiped.empty());
}

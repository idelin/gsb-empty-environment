#include <array>
#include <cstring>

#include "bacnet/clause24/aes128.hpp"
#include "bacnet/clause24/hmac.hpp"
#include "bacnet/clause24/sha256.hpp"

#include "test_framework.hpp"

using namespace bacnet::clause24;

namespace {

Bytes hexBytes(const char* hex) { return bytesFromHex(hex); }

std::array<Byte, 16> hex16(const char* hex) {
    Bytes b = hexBytes(hex);
    std::array<Byte, 16> out{};
    std::memcpy(out.data(), b.data(), 16);
    return out;
}

} // namespace

TEST_CASE("sha256 known answer vectors") {
    CHECK_EQ(toHex(ByteView(sha256(Bytes{}))),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    const Bytes abc = hexBytes("616263");
    CHECK_EQ(toHex(ByteView(sha256(abc))),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    // Classic 56-byte two-block FIPS vector, supplied as ASCII to avoid
    // hand-transcription errors in the hex encoding.
    const char* twoBlockText =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const Bytes twoBlock(twoBlockText, twoBlockText + std::strlen(twoBlockText));
    CHECK_EQ(toHex(ByteView(sha256(twoBlock))),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    Sha256 streaming;
    streaming.update(hexBytes("6162"));
    streaming.update(hexBytes("63"));
    CHECK_EQ(toHex(ByteView(streaming.finalize())),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

TEST_CASE("hmac-sha256 rfc4231 vectors and 128-bit truncation") {
    // Case 1: key = 0x0b * 20, data = "Hi There".
    Bytes key1(20, 0x0b);
    const Bytes data1 = hexBytes("4869205468657265");
    std::array<Byte, 32> mac1 = hmacSha256(key1, data1);
    CHECK_EQ(toHex(ByteView(mac1)),
             std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    std::array<Byte, 16> trunc1 = hmacSha256Truncated128(
        key1.data(), key1.size(), data1.data(), data1.size());
    CHECK_EQ(toHex(ByteView(trunc1)),
             std::string("b0344c61d8db38535ca8afceaf0bf12b"));

    // Case 2: key = "Jefe", data = "what do ya want for nothing?".
    const Bytes key2 = hexBytes("4a656665");
    const Bytes data2 = hexBytes(
        "7768617420646f2079612077616e7420666f72206e6f7468696e673f");
    std::array<Byte, 32> mac2 = hmacSha256(key2, data2);
    CHECK_EQ(toHex(ByteView(mac2)),
             std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));

    // Key longer than the 64-byte block is hashed first (RFC 2104).
    Bytes longKey(100, 0x42);
    const Bytes msg = hexBytes("616263");
    std::array<Byte, 32> macLong = hmacSha256(longKey, msg);
    CHECK(macLong != hmacSha256(Bytes(64, 0x42), msg));
}

TEST_CASE("aes-128 fips-197 block vector") {
    const std::array<Byte, 16> key = hex16("000102030405060708090a0b0c0d0e0f");
    const std::array<Byte, 16> plain = hex16("00112233445566778899aabbccddeeff");
    const std::string expectedCipher = "69c4e0d86a7b0430d8cdb78070b4c55a";

    Aes128 cipher(key);
    std::array<Byte, 16> out{};
    cipher.encryptBlock(plain.data(), out.data());
    CHECK_EQ(toHex(ByteView(out)), expectedCipher);

    std::array<Byte, 16> back{};
    cipher.decryptBlock(out.data(), back.data());
    CHECK(constantTimeEqual(back.data(), plain.data(), 16));
}

TEST_CASE("aes-128-cbc nist vector without padding") {
    const std::array<Byte, 16> key = hex16("2b7e151628aed2a6abf7158809cf4f3c");
    const std::array<Byte, 16> iv = hex16("000102030405060708090a0b0c0d0e0f");
    const Bytes plain = hexBytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    const std::string expectedCipher =
        "7649abac8119b246cee98e9b12e9197d"
        "5086cb9b507219ee95db113a917678b2"
        "73bed6b8e3c1743b7116e69e22229516"
        "3ff1caa1681fac09120eca307586e1a7";

    Aes128 cipher(key);
    Bytes ciphertext = cbcEncryptBlocks(cipher, iv, ByteView(plain));
    CHECK_EQ(toHex(ByteView(ciphertext)), expectedCipher);

    Bytes recovered = cbcDecryptBlocks(cipher, iv, ByteView(ciphertext));
    CHECK(recovered == plain);
}

TEST_CASE("pkcs7 padding validation is strict and constant-shape") {
    CHECK(validPkcs7Padding(ByteView(pkcs7Pad(Bytes{}))));
    CHECK(validPkcs7Padding(ByteView(pkcs7Pad(Bytes{0x41}))));
    CHECK(validPkcs7Padding(ByteView(pkcs7Pad(Bytes(15, 0x41)))));
    CHECK(validPkcs7Padding(ByteView(pkcs7Pad(Bytes(16, 0x41)))));
    CHECK(validPkcs7Padding(ByteView(pkcs7Pad(Bytes(17, 0x41)))));

    Bytes badZeroLast(32, 0x41);
    badZeroLast[31] = 0x00;
    CHECK_FALSE(validPkcs7Padding(ByteView(badZeroLast)));

    Bytes badPadValue(32, 0x41);
    badPadValue[31] = 0x11; // pad length 17 out of range
    CHECK_FALSE(validPkcs7Padding(ByteView(badPadValue)));

    Bytes mismatched(32, 0x41);
    mismatched[30] = 0x01;
    mismatched[31] = 0x02; // claims pad=2 but previous byte is not 0x02
    CHECK_FALSE(validPkcs7Padding(ByteView(mismatched)));

    Bytes truncated(15, 0x01);
    CHECK_FALSE(validPkcs7Padding(ByteView(truncated)));
    CHECK_FALSE(validPkcs7Padding(ByteView(Bytes{})));

    Bytes stripped;
    Bytes oneByte = pkcs7Pad(Bytes{0x7e});
    CHECK(stripPkcs7Padding(stripped, ByteView(oneByte)));
    CHECK(stripped == Bytes{0x7e});
}

TEST_CASE("aes-cbc high level roundtrips all boundary lengths") {
    const std::array<Byte, 16> key = hex16("000102030405060708090a0b0c0d0e0f");
    const std::array<Byte, 16> iv = hex16("ffeeddccbbaa99887766554433221100");
    for (std::size_t length : {0u, 1u, 15u, 16u, 17u, 31u, 32u, 33u, 100u}) {
        Bytes plain(length);
        for (std::size_t i = 0; i < length; ++i) plain[i] = static_cast<Byte>(i * 7 + 1);
        Bytes ciphertext = aes128CbcEncrypt(key, iv, ByteView(plain));
        CHECK_EQ(ciphertext.size(), ((length / 16) + 1) * 16);
        Result<Bytes> decrypted = aes128CbcDecrypt(key, iv, ByteView(ciphertext));
        CHECK(decrypted.ok());
        CHECK(decrypted.value() == plain);
    }

    Result<Bytes> misaligned = aes128CbcDecrypt(key, iv, ByteView(Bytes(17, 0x10)));
    CHECK_EQ(misaligned.error(), Error::PaddingInvalid);
}

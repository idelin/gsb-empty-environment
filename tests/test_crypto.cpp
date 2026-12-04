#include "bpsec/aes_gcm.h"
#include "bpsec/bytes.h"
#include "bpsec/sha256.h"
#include "test_framework.hpp"

#include <cstring>
#include <string>

using namespace bpsec;

TEST_CASE(sha256_known_answer_vectors) {
  CHECK_EQ(hexEncode(sha256(ByteView(std::string("")))),
           std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  CHECK_EQ(hexEncode(sha256(ByteView(std::string("abc")))),
           std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const std::string longInput(200, 'x');
  Sha256 hasher;
  hasher.update(ByteView(longInput));
  Bytes digest = hasher.finalize();
  CHECK_EQ(digest.size(), 32u);
  CHECK(constantTimeEqual(digest, sha256(ByteView(longInput))));
}

TEST_CASE(hmac_sha256_rfc4231_and_oracle) {
  Bytes key1(20, 0x0b);
  Bytes mac1 = hmacSha256(ByteView(key1), ByteView(std::string("Hi There")));
  CHECK_EQ(hexEncode(mac1),
           std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

  const char* keyText = "BIB-HMAC-KEY-0123456789";
  const char* messageText = "DeepSpace payload block 001";
  Bytes key(reinterpret_cast<const std::uint8_t*>(keyText),
            reinterpret_cast<const std::uint8_t*>(keyText) + std::strlen(keyText));
  Bytes message(reinterpret_cast<const std::uint8_t*>(messageText),
                reinterpret_cast<const std::uint8_t*>(messageText) + std::strlen(messageText));
  Bytes mac = hmacSha256(ByteView(key), ByteView(message));
  // Generated independently with Node crypto (OpenSSL HMAC-SHA-256).
  CHECK_EQ(hexEncode(mac),
           std::string("5763e1ce74e9b267850180a1fcb4b59a9536ab5f3f5169b5e19ad74c7214216e"));
}

TEST_CASE(aes128_block_fips197_vector) {
  Bytes key = hexDecode("000102030405060708090a0b0c0d0e0f");
  Bytes plain = hexDecode("00112233445566778899aabbccddeeff");
  std::uint8_t cipher[16];
  aes128EncryptBlock(key.data(), plain.data(), cipher);
  CHECK_EQ(hexEncode(ByteView(cipher, 16)),
           std::string("69c4e0d86a7b0430d8cdb78070b4c55a"));
}

TEST_CASE(aes128_gcm_known_answer_vectors) {
  // Vector 1: key/iv/aad/plaintext cross-checked with Node crypto (OpenSSL).
  {
    Bytes key = hexDecode("000102030405060708090a0b0c0d0e0f");
    Bytes iv = hexDecode("0f0e0d0c0b0a090807060504");
    Bytes aad = hexDecode("aabbccdd");
    Bytes pt = hexDecode("48656c6c6f20425053656321");
    GcmResult result = aes128GcmEncrypt(ByteView(key), ByteView(iv), ByteView(aad),
                                         ByteView(pt));
    CHECK_EQ(hexEncode(result.ciphertext), std::string("6a01b932a31e7e333642a599"));
    CHECK_EQ(hexEncode(result.tag), std::string("0d4ce7d7308758498fc22606ab6c3dbd"));

    Bytes recovered;
    bool ok = aes128GcmDecrypt(ByteView(key), ByteView(iv), ByteView(aad),
                               ByteView(result.ciphertext), ByteView(result.tag), recovered);
    CHECK(ok);
    CHECK_EQ(recovered, pt);
  }

  // Vector 2: zero key/IV, empty plaintext and AAD (standard GCM vector).
  {
    Bytes key(16, 0);
    Bytes iv(12, 0);
    Bytes empty;
    GcmResult result = aes128GcmEncrypt(ByteView(key), ByteView(iv), ByteView(empty),
                                         ByteView(empty));
    CHECK(result.ciphertext.empty());
    CHECK_EQ(hexEncode(result.tag), std::string("58e2fccefa7e3061367f1d57a4e7455a"));
  }

  // Vector 3: FIPS-style key with zero IV and one block of plaintext.
  {
    Bytes key = hexDecode("2b7e151628aed2a6abf7158809cf4f3c");
    Bytes iv(12, 0);
    Bytes pt = hexDecode("6bc1bee22e409f96e93d7e117393172a");
    Bytes empty;
    GcmResult result = aes128GcmEncrypt(ByteView(key), ByteView(iv), ByteView(empty),
                                         ByteView(pt));
    CHECK_EQ(hexEncode(result.ciphertext),
             std::string("fcfe901166397d94962a4a214c6108a3"));
    CHECK_EQ(hexEncode(result.tag),
             std::string("84dc54ba7c55317668431103c47cf289"));
  }
}

TEST_CASE(aes128_gcm_tamper_is_detected) {
  Bytes key = hexDecode("000102030405060708090a0b0c0d0e0f");
  Bytes iv = hexDecode("000102030405060708090a0b");
  Bytes aad = hexDecode("01020304");
  Bytes pt = Bytes(64, 0x5a);
  GcmResult result = aes128GcmEncrypt(ByteView(key), ByteView(iv), ByteView(aad),
                                       ByteView(pt));

  Bytes recovered;
  CHECK(aes128GcmDecrypt(ByteView(key), ByteView(iv), ByteView(aad),
                         ByteView(result.ciphertext), ByteView(result.tag), recovered));
  CHECK_EQ(recovered, pt);

  Bytes tamperedCt = result.ciphertext;
  tamperedCt[10] ^= 0x01;
  CHECK_FALSE(aes128GcmDecrypt(ByteView(key), ByteView(iv), ByteView(aad),
                               ByteView(tamperedCt), ByteView(result.tag), recovered));

  Bytes tamperedTag = result.tag;
  tamperedTag[0] ^= 0xff;
  CHECK_FALSE(aes128GcmDecrypt(ByteView(key), ByteView(iv), ByteView(aad),
                               ByteView(result.ciphertext), ByteView(tamperedTag), recovered));

  Bytes wrongAad = aad;
  wrongAad[0] ^= 0x01;
  CHECK_FALSE(aes128GcmDecrypt(ByteView(key), ByteView(iv), ByteView(wrongAad),
                               ByteView(result.ciphertext), ByteView(result.tag), recovered));
}

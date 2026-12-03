#include "test_framework.hpp"
#include "test_util.hpp"

#include "nas5g/aes.hpp"
#include "nas5g/cmac.hpp"
#include "nas5g/eia2.hpp"
#include "nas5g/nea2.hpp"
#include "nas5g/bytes.hpp"

#include <cstring>

using namespace nas5g;
using namespace nas5g_test;

NAS_TEST(aes128_matches_fips197_known_answer) {
  Key128 key = makeKey(0x00);  // 00 01 02 ... 0F
  ByteVector plaintext = hexBytes("00112233445566778899aabbccddeeff");
  ByteVector expected = hexBytes("69c4e0d86a7b0430d8cdb78070b4c55a");

  Aes128 cipher(key);
  uint8_t output[16];
  cipher.encryptBlock(plaintext.data(), output);

  NAS_CHECK(std::memcmp(output, expected.data(), 16) == 0);
}

NAS_TEST(aes128_block_is_deterministic_and_key_sensitive) {
  Key128 key = makeKey(0x10);
  ByteVector block = hexBytes("0123456789abcdef0123456789abcdef");
  uint8_t first[16];
  uint8_t second[16];
  Aes128(key).encryptBlock(block.data(), first);
  Aes128(key).encryptBlock(block.data(), second);
  NAS_CHECK(std::memcmp(first, second, 16) == 0);

  Key128 otherKey = makeKey(0x11);
  uint8_t other[16];
  Aes128(otherKey).encryptBlock(block.data(), other);
  NAS_CHECK(std::memcmp(first, other, 16) != 0);
}

NAS_TEST(aes_cmac_matches_rfc4493_vectors) {
  // RFC 4493 test key (128-bit).
  Key128 key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
  uint8_t mac[16];

  aesCmacCompute(key.data(), nullptr, 0, mac);
  NAS_CHECK_EQ(toHex(mac, 16),
               std::string("bb1d6929e95937287fa37d129b756746"));

  ByteVector message16 = hexBytes("6bc1bee22e409f96e93d7e117393172a");
  aesCmacCompute(key.data(), message16.data(), message16.size(), mac);
  NAS_CHECK_EQ(toHex(mac, 16),
               std::string("070a16b46b4d4144f79bdd9dd04a287c"));

  ByteVector message40 = hexBytes(
      "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411");
  NAS_CHECK_EQ(message40.size(), 40u);
  aesCmacCompute(key.data(), message40.data(), message40.size(), mac);
  NAS_CHECK_EQ(toHex(mac, 16),
               std::string("dfa66747de9ae63030ca32611497c827"));
}

NAS_TEST(eia2_nas_mac_is_deterministic_and_binds_count_direction_key) {
  Key128 key = makeKey(0x30);
  ByteVector message =
      hexBytes("7e0100000000000000077e005e01020304");

  uint8_t macA[kNasMacLength];
  uint8_t macB[kNasMacLength];
  computeNasEia2Mac4(key, 7, Direction::Uplink, message.data(),
                     message.size(), macA);
  computeNasEia2Mac4(key, 7, Direction::Uplink, message.data(),
                     message.size(), macB);
  NAS_CHECK(constantTimeEqual(macA, macB, kNasMacLength));

  computeNasEia2Mac4(key, 8, Direction::Uplink, message.data(),
                     message.size(), macB);
  NAS_CHECK(!constantTimeEqual(macA, macB, kNasMacLength));

  computeNasEia2Mac4(key, 7, Direction::Downlink, message.data(),
                     message.size(), macB);
  NAS_CHECK(!constantTimeEqual(macA, macB, kNasMacLength));

  Key128 otherKey = makeKey(0x31);
  computeNasEia2Mac4(otherKey, 7, Direction::Uplink, message.data(),
                     message.size(), macB);
  NAS_CHECK(!constantTimeEqual(macA, macB, kNasMacLength));

  // The NAS MAC is the truncated 4-octet CMAC tag and verify helper agrees.
  NAS_CHECK(verifyNasEia2Mac4(key, 7, Direction::Uplink, message.data(),
                              message.size(), macA));
  uint8_t badMac[kNasMacLength] = {
      static_cast<uint8_t>(macA[0] ^ 0xFF), macA[1], macA[2], macA[3]};
  NAS_CHECK(!verifyNasEia2Mac4(key, 7, Direction::Uplink, message.data(),
                               message.size(), badMac));
}

NAS_TEST(nea2_ctr_roundtrip_and_parameter_binding) {
  Key128 key = makeKey(0x50);
  ByteVector plaintext =
      hexBytes("7e0200000000000000017e005d22030405060708");

  ByteVector ciphertext =
      encryptNasNea2(key, 11, Direction::Uplink, ByteSpan(plaintext));
  NAS_CHECK(ciphertext.size() == plaintext.size());
  NAS_CHECK(ciphertext != plaintext);

  ByteVector recovered =
      decryptNasNea2(key, 11, Direction::Uplink, ByteSpan(ciphertext));
  NAS_CHECK(recovered == plaintext);

  ByteVector wrongCount =
      decryptNasNea2(key, 12, Direction::Uplink, ByteSpan(ciphertext));
  NAS_CHECK(wrongCount != plaintext);

  ByteVector wrongDirection =
      decryptNasNea2(key, 11, Direction::Downlink, ByteSpan(ciphertext));
  NAS_CHECK(wrongDirection != plaintext);
}

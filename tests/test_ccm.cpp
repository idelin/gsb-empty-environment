#include "aes128_ref.hpp"
#include "test_framework.hpp"
#include "whart/ccm.hpp"

#include <array>
#include <cstdint>
#include <vector>

WHART_TEST(ccm_rfc3610_packet_vector_1) {
  whart::Key key{};
  for (std::uint8_t i = 0; i < 16; ++i) {
    key[i] = static_cast<std::uint8_t>(0xC0U + i);
  }
  whart::Nonce nonce{0x00, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00,
                     0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
  std::vector<std::uint8_t> aad(8);
  for (std::uint8_t i = 0; i < 8; ++i) {
    aad[i] = i;
  }
  std::vector<std::uint8_t> plaintext(23);
  for (std::uint8_t i = 0; i < 23; ++i) {
    plaintext[i] = static_cast<std::uint8_t>(0x08U + i);
  }

  const std::uint8_t expected_ciphertext[23] = {
      0x58, 0x8C, 0x97, 0x9A, 0x61, 0xC6, 0x63, 0xD2,
      0xF0, 0x66, 0xD0, 0xC2, 0xC0, 0xF9, 0x89, 0x80,
      0x6D, 0x5F, 0x6B, 0x61, 0xDA, 0xC3, 0x84};
  const std::uint8_t expected_tag[8] = {0x17, 0xE8, 0xD1, 0x2C,
                                        0xFD, 0xF9, 0x26, 0xE0};

  std::vector<std::uint8_t> ciphertext;
  std::array<std::uint8_t, 16> tag{};
  const auto aes = whart_test::make_aes128();
  CHECK(whart::ccm_star_encrypt(aes, key, nonce, whart::view(aad),
                                whart::view(plaintext), 8, ciphertext, tag));
  CHECK_EQ(ciphertext.size(), plaintext.size());
  for (std::size_t i = 0; i < ciphertext.size(); ++i) {
    CHECK_EQ(ciphertext[i], expected_ciphertext[i]);
  }
  for (std::size_t i = 0; i < 8; ++i) {
    CHECK_EQ(tag[i], expected_tag[i]);
  }

  std::vector<std::uint8_t> decrypted;
  CHECK(whart::ccm_star_decrypt(aes, key, nonce, whart::view(aad),
                                whart::view(ciphertext), tag.data(), 8,
                                decrypted));
  CHECK_EQ(decrypted.size(), plaintext.size());
  for (std::size_t i = 0; i < plaintext.size(); ++i) {
    CHECK_EQ(decrypted[i], plaintext[i]);
  }
}

WHART_TEST(ccm_star_roundtrip_and_mic_rejection) {
  whart::Key key{};
  for (std::uint8_t i = 0; i < 16; ++i) {
    key[i] = static_cast<std::uint8_t>(i * 7U + 3U);
  }
  const whart::Nonce nonce =
      whart::build_nonce(whart::SecurityDomain::Session, 0x123456789AULL,
                         0x1ABC, whart::Address::from_nickname(0x0001),
                         whart::Address::from_nickname(0x1234));
  std::vector<std::uint8_t> aad{0x03, 0x40, 0x12, 0x34, 0x00, 0x01};
  std::vector<std::uint8_t> plaintext{0xDE, 0xAD, 0xBE, 0xEF, 0x00,
                                      0x01, 0x02, 0x03, 0x04};
  std::vector<std::uint8_t> ciphertext;
  std::array<std::uint8_t, 16> tag{};
  const auto aes = whart_test::make_aes128();

  CHECK(whart::ccm_star_encrypt(aes, key, nonce, whart::view(aad),
                                whart::view(plaintext), 4, ciphertext, tag));
  std::vector<std::uint8_t> decrypted;
  CHECK(whart::ccm_star_decrypt(aes, key, nonce, whart::view(aad),
                                whart::view(ciphertext), tag.data(), 4,
                                decrypted));
  CHECK_EQ(decrypted.size(), plaintext.size());
  for (std::size_t i = 0; i < plaintext.size(); ++i) {
    CHECK_EQ(decrypted[i], plaintext[i]);
  }

  tag[3] ^= 0x01;
  CHECK(!whart::ccm_star_decrypt(aes, key, nonce, whart::view(aad),
                                 whart::view(ciphertext), tag.data(), 4,
                                 decrypted));
  CHECK(decrypted.empty());
}

WHART_TEST(ccm_star_nonce_domains_are_distinct) {
  const auto dst = whart::Address::from_eui64(0x1122334455667788ULL);
  const auto src = whart::Address::from_eui64(0x99AABBCCDDEEFF00ULL);
  const auto broadcast =
      whart::build_nonce(whart::SecurityDomain::Broadcast, 0x12345, 0x1ABC,
                         dst, src);
  const auto join = whart::build_nonce(whart::SecurityDomain::Join, 0x12345,
                                       0x1ABC, dst, src);
  const auto session = whart::build_nonce(whart::SecurityDomain::Session,
                                          0x12345, 0x1ABC, dst, src);

  CHECK_EQ(broadcast[0] & 0x03U, 0x00U);
  CHECK_EQ(join[0] & 0x03U, 0x01U);
  CHECK_EQ(session[0] & 0x03U, 0x02U);
  CHECK_EQ(broadcast[8], 0xFFU);
  CHECK_EQ(broadcast[9], 0xFFU);
  CHECK(join != session);
  CHECK_EQ(broadcast[1], 0x00U);
  CHECK_EQ(broadcast[5], 0x45U);
}

WHART_TEST(constant_time_compare) {
  const std::uint8_t a[4] = {1, 2, 3, 4};
  const std::uint8_t b[4] = {1, 2, 3, 4};
  const std::uint8_t c[4] = {1, 2, 3, 5};
  CHECK(whart::constant_time_equal(a, b, 4));
  CHECK(!whart::constant_time_equal(a, c, 4));
}

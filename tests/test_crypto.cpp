#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "tetra_aie/sha256.hpp"
#include "tetra_aie/stream_cipher.hpp"

#include "test_util.hpp"

namespace {

std::string hex(const std::uint8_t* data, std::size_t len) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    out += digits[data[i] >> 4];
    out += digits[data[i] & 0x0f];
  }
  return out;
}

std::string hex(const std::array<std::uint8_t, 32>& digest) {
  return hex(digest.data(), digest.size());
}

} // namespace

int main() {
  // FIPS 180-4 known-answer vectors.
  CHECK(hex(tetra::sha256(nullptr, 0)) ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  const std::vector<std::uint8_t> abc{'a', 'b', 'c'};
  CHECK(hex(tetra::sha256(abc)) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  // RFC 4231 HMAC-SHA-256 test case 1.
  const std::vector<std::uint8_t> key1(20, 0x0b);
  const std::string data1 = "Hi There";
  CHECK(hex(tetra::hmacSha256(
            key1.data(), key1.size(),
            reinterpret_cast<const std::uint8_t*>(data1.data()),
            data1.size())) ==
        "b0344c61d8db38535ca8afceaf0bf12b"
        "881dc200c9833da726e9376c2e32cff7");

  // RFC 4231 HMAC-SHA-256 test case 2.
  const std::string key2 = "Jefe";
  const std::string data2 = "what do ya want for nothing?";
  CHECK(hex(tetra::hmacSha256(
            reinterpret_cast<const std::uint8_t*>(key2.data()), key2.size(),
            reinterpret_cast<const std::uint8_t*>(data2.data()),
            data2.size())) ==
        "5bdcc146bf60754e6a042426089575c7"
        "5a003f089d2739839dec58b964ec3843");

  // Stream cipher: encrypt/decrypt round trip over several keystream blocks.
  std::array<std::uint8_t, 32> key{};
  std::array<std::uint8_t, 16> iv{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(i * 7 + 1);
  }
  for (std::size_t i = 0; i < iv.size(); ++i) {
    iv[i] = static_cast<std::uint8_t>(i * 3 + 2);
  }
  std::vector<std::uint8_t> plaintext(100);
  for (std::size_t i = 0; i < plaintext.size(); ++i) {
    plaintext[i] = static_cast<std::uint8_t>(i);
  }
  const auto ciphertext = tetra::applyStreamCipher(key, iv, plaintext);
  CHECK(ciphertext.size() == plaintext.size());
  CHECK(ciphertext != plaintext);
  CHECK(tetra::applyStreamCipher(key, iv, ciphertext) == plaintext);

  // A different IV must produce a different keystream.
  auto iv2 = iv;
  iv2[0] ^= 0x01;
  CHECK(tetra::applyStreamCipher(key, iv2, plaintext) != ciphertext);

  return testutil::summary("crypto");
}

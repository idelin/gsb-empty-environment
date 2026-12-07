#include "ghn/security.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ghn::security {
namespace {

constexpr std::size_t kCcmCounterLength = 2;
constexpr std::size_t kMaximumCcmMessageSize = 0xFFFF;

bool validTagLength(std::size_t tag_length) {
  return tag_length >= 4 && tag_length <= kAuthenticationTagSize &&
         (tag_length % 2U) == 0U;
}

void setError(std::string* error, const char* message) {
  if (error != nullptr) {
    *error = message;
  }
}

void xorInto(Block128& target, const Block128& value) {
  for (std::size_t i = 0; i < target.size(); ++i) {
    target[i] ^= value[i];
  }
}

Block128 makeB0(const Nonce13& nonce, std::size_t message_length,
                std::size_t tag_length, bool has_aad) {
  Block128 block{};
  const Byte tag_field = static_cast<Byte>(((tag_length - 2U) / 2U) << 3U);
  const Byte flags = static_cast<Byte>(
      (has_aad ? 0x40U : 0x00U) | tag_field |
      static_cast<Byte>(kCcmCounterLength - 1U));
  block[0] = flags;
  std::copy(nonce.begin(), nonce.end(), block.begin() + 1);
  block[14] = static_cast<Byte>(message_length >> 8U);
  block[15] = static_cast<Byte>(message_length);
  return block;
}

Block128 makeCounterBlock(const Nonce13& nonce, std::uint16_t counter) {
  Block128 block{};
  block[0] = static_cast<Byte>(kCcmCounterLength - 1U);
  std::copy(nonce.begin(), nonce.end(), block.begin() + 1);
  block[14] = static_cast<Byte>(counter >> 8U);
  block[15] = static_cast<Byte>(counter);
  return block;
}

Block128 computeMac(const Key128& key, const Nonce13& nonce,
                    const std::vector<Byte>& aad,
                    const std::vector<Byte>& plaintext,
                    std::size_t tag_length) {
  Block128 mac{};
  const Block128 b0 = makeB0(nonce, plaintext.size(), tag_length, !aad.empty());
  xorInto(mac, b0);
  mac = aes128EncryptBlock(key, mac);

  if (!aad.empty()) {
    std::vector<Byte> encoded_aad(2U + aad.size(), 0);
    encoded_aad[0] = static_cast<Byte>(aad.size() >> 8U);
    encoded_aad[1] = static_cast<Byte>(aad.size());
    std::copy(aad.begin(), aad.end(), encoded_aad.begin() + 2);
    const std::size_t total_blocks = (encoded_aad.size() + 15U) / 16U;
    encoded_aad.resize(total_blocks * 16U, 0);
    for (std::size_t block_index = 0; block_index < total_blocks; ++block_index) {
      Block128 block{};
      std::copy(encoded_aad.begin() +
                    static_cast<std::ptrdiff_t>(block_index * 16U),
                encoded_aad.begin() +
                    static_cast<std::ptrdiff_t>((block_index + 1U) * 16U),
                block.begin());
      xorInto(mac, block);
      mac = aes128EncryptBlock(key, mac);
    }
  }

  const std::size_t total_blocks = (plaintext.size() + 15U) / 16U;
  for (std::size_t block_index = 0; block_index < total_blocks; ++block_index) {
    Block128 block{};
    const std::size_t offset = block_index * 16U;
    const std::size_t take = std::min<std::size_t>(16U, plaintext.size() - offset);
    std::copy(plaintext.begin() + static_cast<std::ptrdiff_t>(offset),
              plaintext.begin() + static_cast<std::ptrdiff_t>(offset + take),
              block.begin());
    xorInto(mac, block);
    mac = aes128EncryptBlock(key, mac);
  }

  return mac;
}

std::vector<Byte> ctrCrypt(const Key128& key, const Nonce13& nonce,
                           const std::vector<Byte>& input) {
  std::vector<Byte> output(input.size(), 0);
  std::uint32_t counter = 1;
  for (std::size_t offset = 0; offset < input.size(); offset += 16U) {
    const Block128 stream =
        aes128EncryptBlock(key, makeCounterBlock(
                                    nonce, static_cast<std::uint16_t>(counter)));
    const std::size_t take = std::min<std::size_t>(16U, input.size() - offset);
    for (std::size_t i = 0; i < take; ++i) {
      output[offset + i] = static_cast<Byte>(input[offset + i] ^ stream[i]);
    }
    ++counter;
  }
  return output;
}

std::array<Byte, kAuthenticationTagSize> finishTag(
    const Key128& key, const Nonce13& nonce, const Block128& mac) {
  const Block128 s0 =
      aes128EncryptBlock(key, makeCounterBlock(nonce, 0));
  std::array<Byte, kAuthenticationTagSize> tag{};
  for (std::size_t i = 0; i < tag.size(); ++i) {
    tag[i] = static_cast<Byte>(mac[i] ^ s0[i]);
  }
  return tag;
}

bool constantTimeEqual(const Byte* left, const Byte* right, std::size_t size) {
  Byte difference = 0;
  for (std::size_t i = 0; i < size; ++i) {
    difference = static_cast<Byte>(difference | (left[i] ^ right[i]));
  }
  return difference == 0;
}

}  // namespace

bool aes128CcmEncrypt(const Key128& key, const Nonce13& nonce,
                      const std::vector<Byte>& aad,
                      const std::vector<Byte>& plaintext,
                      std::vector<Byte>& ciphertext,
                      std::array<Byte, kAuthenticationTagSize>& tag,
                      std::size_t tag_length, std::string* error) {
  if (!validTagLength(tag_length)) {
    setError(error, "tag length must be an even value in [4, 16]");
    return false;
  }
  if (plaintext.size() > kMaximumCcmMessageSize) {
    setError(error, "CCM message exceeds the 16-bit L=2 length limit");
    return false;
  }
  if (aad.size() > kMaximumCcmMessageSize) {
    setError(error, "CCM AAD exceeds the 16-bit L=2 length limit");
    return false;
  }

  const Block128 mac = computeMac(key, nonce, aad, plaintext, tag_length);
  ciphertext = ctrCrypt(key, nonce, plaintext);
  tag = finishTag(key, nonce, mac);
  return true;
}

bool aes128CcmDecrypt(const Key128& key, const Nonce13& nonce,
                      const std::vector<Byte>& aad,
                      const std::vector<Byte>& ciphertext,
                      const std::array<Byte, kAuthenticationTagSize>& tag,
                      std::size_t tag_length, std::vector<Byte>& plaintext,
                      std::string* error) {
  if (!validTagLength(tag_length)) {
    setError(error, "tag length must be an even value in [4, 16]");
    return false;
  }
  if (ciphertext.size() > kMaximumCcmMessageSize) {
    setError(error, "CCM message exceeds the 16-bit L=2 length limit");
    return false;
  }
  if (aad.size() > kMaximumCcmMessageSize) {
    setError(error, "CCM AAD exceeds the 16-bit L=2 length limit");
    return false;
  }

  std::vector<Byte> candidate = ctrCrypt(key, nonce, ciphertext);
  const Block128 mac = computeMac(key, nonce, aad, candidate, tag_length);
  const std::array<Byte, kAuthenticationTagSize> calculated =
      finishTag(key, nonce, mac);
  if (!constantTimeEqual(tag.data(), calculated.data(), tag_length)) {
    plaintext.clear();
    setError(error, "CCM authentication failed");
    return false;
  }

  plaintext = std::move(candidate);
  return true;
}

}  // namespace ghn::security

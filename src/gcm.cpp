#include "gsb/auth/gcm.hpp"

#include <cstring>

#include "gsb/auth/aes128.hpp"

namespace gsb::auth {

namespace {

// GF(2^128) multiplication used by GHASH (SP 800-38D). Bits of X are consumed
// MSB-first; V is shifted right and reduced with R = 0xe1 || 0^120.
void gf128Multiply(const std::uint8_t x[16], const std::uint8_t y[16],
                   std::uint8_t output[16]) {
  std::uint8_t z[16] = {0};
  std::uint8_t v[16];
  std::memcpy(v, y, 16);

  for (int bit = 0; bit < 128; ++bit) {
    if ((x[bit / 8] >> (7 - (bit % 8))) & 0x01) {
      for (int i = 0; i < 16; ++i) {
        z[i] ^= v[i];
      }
    }

    const std::uint8_t lsb = static_cast<std::uint8_t>(v[15] & 0x01);
    for (int i = 15; i > 0; --i) {
      v[i] = static_cast<std::uint8_t>((v[i] >> 1) | ((v[i - 1] & 0x01) << 7));
    }
    v[0] >>= 1;
    if (lsb) {
      v[0] ^= 0xE1;
    }
  }
  std::memcpy(output, z, 16);
}

void xorBlock(std::uint8_t destination[16], const std::uint8_t source[16]) {
  for (int i = 0; i < 16; ++i) {
    destination[i] ^= source[i];
  }
}

// GHASH over AAD and ciphertext, returning the authenticator S (without the
// final AES(J0) masking). H is the AES block-cipher encryption of zero.
std::array<std::uint8_t, 16> ghash(const std::uint8_t h[16],
                                   ByteSpan aad, ByteSpan ciphertext) {
  std::array<std::uint8_t, 16> y{};
  std::uint8_t block[16];

  auto processRegion = [&](ByteSpan region) {
    std::size_t offset = 0;
    while (offset + 16 <= region.size()) {
      std::memcpy(block, region.data() + offset, 16);
      xorBlock(y.data(), block);
      gf128Multiply(y.data(), h, y.data());
      offset += 16;
    }
    if (offset < region.size()) {
      std::memset(block, 0, 16);
      const std::size_t remaining = region.size() - offset;
      std::memcpy(block, region.data() + offset, remaining);
      xorBlock(y.data(), block);
      gf128Multiply(y.data(), h, y.data());
    }
  };

  processRegion(aad);
  processRegion(ciphertext);

  std::memset(block, 0, 16);
  putBe64(block, static_cast<std::uint64_t>(aad.size()) * 8);
  putBe64(block + 8, static_cast<std::uint64_t>(ciphertext.size()) * 8);
  xorBlock(y.data(), block);
  gf128Multiply(y.data(), h, y.data());

  return y;
}

void incrementCounter32(std::uint8_t counter[16]) {
  std::uint32_t value = getBe32(counter + 12);
  ++value;
  putBe32(counter + 12, value);
}

// CTR-mode XOR keystream encryption/decryption (same operation both ways).
void ctrCrypt(const Aes128& aes, std::uint8_t j0[16], ByteSpan input,
              std::uint8_t* output) {
  std::uint8_t counter[16];
  std::memcpy(counter, j0, 16);
  incrementCounter32(counter);  // first data counter is inc32(J0)

  std::uint8_t keystream[16];
  std::size_t offset = 0;
  while (offset < input.size()) {
    aes.encryptBlock(counter, keystream);
    const std::size_t chunk = input.size() - offset < 16 ? input.size() - offset : 16;
    for (std::size_t i = 0; i < chunk; ++i) {
      output[offset + i] = static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
    }
    offset += chunk;
    incrementCounter32(counter);
  }
}

Result<Bytes> sealInternal(ByteSpan key, ByteSpan iv, ByteSpan aad,
                          ByteSpan plaintext) {
  if (key.size() != kGcmKeySize || iv.size() != kGcmIvSize) {
    return AuthError::InvalidConfig;
  }

  Aes128 aes(key);
  const auto h = aes.encryptBlock(std::array<std::uint8_t, 16>{});

  std::uint8_t j0[16] = {0};
  std::memcpy(j0, iv.data(), kGcmIvSize);
  putBe32(j0 + 12, 1);

  Bytes ciphertext(plaintext.size());
  ctrCrypt(aes, j0, plaintext, ciphertext.data());

  const auto s = ghash(h.data(), aad, ByteSpan(ciphertext));
  std::array<std::uint8_t, 16> j0_array{};
  std::memcpy(j0_array.data(), j0, 16);
  const auto tag_mask = aes.encryptBlock(j0_array);

  std::array<std::uint8_t, kGcmTagSize> tag{};
  for (std::size_t i = 0; i < kGcmTagSize; ++i) {
    tag[i] = static_cast<std::uint8_t>(s[i] ^ tag_mask[i]);
  }

  Bytes sealed;
  sealed.reserve(ciphertext.size() + tag.size());
  sealed.insert(sealed.end(), ciphertext.begin(), ciphertext.end());
  sealed.insert(sealed.end(), tag.begin(), tag.end());

  return sealed;
}

}  // namespace

void gcmGhfMultiply(const std::uint8_t x[16], const std::uint8_t y[16],
                     std::uint8_t output[16]) {
  gf128Multiply(x, y, output);
}

Result<Bytes> gcmSeal(ByteSpan key, ByteSpan iv, ByteSpan aad, ByteSpan plaintext) {
  return sealInternal(key, iv, aad, plaintext);
}

Result<Bytes> gcmOpen(ByteSpan key, ByteSpan iv, ByteSpan aad, ByteSpan sealed) {
  if (key.size() != kGcmKeySize || iv.size() != kGcmIvSize) {
    return AuthError::InvalidConfig;
  }
  if (sealed.size() < kGcmTagSize) {
    return AuthError::CryptoFailure;  // truncated ciphertext/tag
  }

  const std::size_t ciphertext_size = sealed.size() - kGcmTagSize;
  ByteSpan ciphertext(sealed.data(), ciphertext_size);
  ByteSpan supplied_tag(sealed.data() + ciphertext_size, kGcmTagSize);

  Aes128 aes(key);
  const auto h = aes.encryptBlock(std::array<std::uint8_t, 16>{});

  std::uint8_t j0[16] = {0};
  std::memcpy(j0, iv.data(), kGcmIvSize);
  putBe32(j0 + 12, 1);

  const auto s = ghash(h.data(), aad, ciphertext);
  std::array<std::uint8_t, 16> j0_array{};
  std::memcpy(j0_array.data(), j0, 16);
  const auto tag_mask = aes.encryptBlock(j0_array);

  std::array<std::uint8_t, kGcmTagSize> expected_tag{};
  for (std::size_t i = 0; i < kGcmTagSize; ++i) {
    expected_tag[i] = static_cast<std::uint8_t>(s[i] ^ tag_mask[i]);
  }

  if (!constantTimeEqual(ByteSpan(expected_tag), supplied_tag)) {
    return AuthError::CryptoFailure;
  }

  Bytes plaintext(ciphertext_size);
  ctrCrypt(aes, j0, ciphertext, plaintext.data());
  return plaintext;
}

}  // namespace gsb::auth

#include "sha256.hpp"

#include <cstring>

namespace ikev2guard::crypto {

namespace {

constexpr std::uint32_t kRoundConstants[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

std::uint32_t rotr32(std::uint32_t value, unsigned int shift) {
  return (value >> shift) | (value << (32U - shift));
}

void storeBe32(std::uint8_t* out, std::uint32_t value) {
  out[0] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
  out[1] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
  out[2] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
  out[3] = static_cast<std::uint8_t>(value & 0xffU);
}

std::uint32_t loadBe32(const std::uint8_t* in) {
  return (static_cast<std::uint32_t>(in[0]) << 24) |
         (static_cast<std::uint32_t>(in[1]) << 16) |
         (static_cast<std::uint32_t>(in[2]) << 8) |
         static_cast<std::uint32_t>(in[3]);
}

void compressBlock(std::uint32_t state[8], const std::uint8_t block[64]) {
  std::uint32_t words[64];
  for (unsigned int i = 0; i < 16; ++i) {
    words[i] = loadBe32(block + i * 4U);
  }
  for (unsigned int i = 16; i < 64; ++i) {
    std::uint32_t s0 = rotr32(words[i - 15], 7) ^ rotr32(words[i - 15], 18) ^
                       (words[i - 15] >> 3);
    std::uint32_t s1 = rotr32(words[i - 2], 17) ^ rotr32(words[i - 2], 19) ^
                       (words[i - 2] >> 10);
    words[i] = words[i - 16] + s0 + words[i - 7] + s1;
  }

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];
  std::uint32_t f = state[5];
  std::uint32_t g = state[6];
  std::uint32_t h = state[7];

  for (unsigned int i = 0; i < 64; ++i) {
    std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    std::uint32_t ch = (e & f) ^ ((~e) & g);
    std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + words[i];
    std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    std::uint32_t temp2 = s0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
}

} // namespace

void sha256(const std::uint8_t* data, std::size_t length,
            std::uint8_t digest[32]) {
  std::uint32_t state[8] = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U,
                           0xa54ff53aU, 0x510e527fU, 0x9b05688cU,
                           0x1f83d9abU, 0x5be0cd19U};

  std::uint64_t bit_length = static_cast<std::uint64_t>(length) * 8ULL;
  std::size_t offset = 0;

  while (length - offset >= 64U) {
    compressBlock(state, data + offset);
    offset += 64U;
  }

  std::uint8_t padded[128];
  std::size_t remaining = length - offset;
  std::memcpy(padded, data + offset, remaining);
  padded[remaining] = 0x80U;

  std::size_t pad_length = remaining + 1U;
  if (pad_length > 56U) {
    while (pad_length < 64U) {
      padded[pad_length++] = 0x00U;
    }
    compressBlock(state, padded);
    pad_length = 0;
  }
  while (pad_length < 56U) {
    padded[pad_length++] = 0x00U;
  }
  for (int i = 7; i >= 0; --i) {
    padded[pad_length++] =
        static_cast<std::uint8_t>((bit_length >> static_cast<unsigned>(i * 8)) &
                                  0xffULL);
  }
  compressBlock(state, padded);

  for (unsigned int i = 0; i < 8; ++i) {
    storeBe32(digest + i * 4U, state[i]);
  }
}

void hmacSha256(const std::uint8_t* key, std::size_t key_length,
                const std::uint8_t* message, std::size_t message_length,
                std::uint8_t mac[32]) {
  std::uint8_t normalized_key[64] = {};
  if (key_length > 64U) {
    sha256(key, key_length, normalized_key);
  } else {
    std::memcpy(normalized_key, key, key_length);
  }

  std::uint8_t ipad[64];
  std::uint8_t opad[64];
  for (std::size_t i = 0; i < 64U; ++i) {
    ipad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
    opad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5cU);
  }

  std::vector<std::uint8_t> inner;
  inner.reserve(64U + message_length);
  inner.insert(inner.end(), ipad, ipad + 64U);
  inner.insert(inner.end(), message, message + message_length);
  std::uint8_t inner_digest[32];
  sha256(inner.data(), inner.size(), inner_digest);

  std::uint8_t outer_input[96];
  std::memcpy(outer_input, opad, 64);
  std::memcpy(outer_input + 64, inner_digest, 32);
  sha256(outer_input, sizeof(outer_input), mac);
}

bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b,
                       std::size_t length) {
  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < length; ++i) {
    difference = static_cast<std::uint8_t>(difference ^ a[i] ^ b[i]);
  }
  return difference == 0;
}

std::vector<std::uint8_t> hmacSha256Vector(
    const std::vector<std::uint8_t>& key,
    const std::vector<std::uint8_t>& message) {
  std::vector<std::uint8_t> mac(32);
  hmacSha256(key.data(), key.size(), message.data(), message.size(),
             mac.data());
  return mac;
}

} // namespace ikev2guard::crypto

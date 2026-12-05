#include "iec62351_6/crypto.hpp"

#include "iec62351_6/types.hpp"

#include <cstring>
#include <stdexcept>

namespace iec62351_6::crypto {

namespace {

constexpr uint32_t kSha256K[64] = {
    0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u, 0x3956C25Bu, 0x59F111F1u,
    0x923F82A4u, 0xAB1C5ED5u, 0xD807AA98u, 0x12835B01u, 0x243185BEu, 0x550C7DC3u,
    0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u, 0xE49B69C1u, 0xEFBE4786u,
    0x0FC19DC6u, 0x240CA1CCu, 0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu,
    0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u, 0xC6E00BF3u, 0xD5A79147u,
    0x06CA6351u, 0x14292967u, 0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u,
    0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u, 0xA2BFE8A1u, 0xA81A664Bu,
    0xC24B8B70u, 0xC76C51A3u, 0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u,
    0x19A4C116u, 0x1E376C08u, 0x2748774Cu, 0x34B0BCB5u, 0x391C0CB3u, 0x4ED8AA4Au,
    0x5B9CCA4Fu, 0x682E6FF3u, 0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u,
    0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u};

uint32_t rotr32(uint32_t value, unsigned int shift) {
  return (value >> shift) | (value << (32 - shift));
}

void storeBe32(uint32_t value, uint8_t* output) {
  output[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
  output[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  output[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  output[3] = static_cast<uint8_t>(value & 0xFFu);
}

uint32_t loadBe32(const uint8_t* input) {
  return (static_cast<uint32_t>(input[0]) << 24) |
         (static_cast<uint32_t>(input[1]) << 16) |
         (static_cast<uint32_t>(input[2]) << 8) |
         static_cast<uint32_t>(input[3]);
}

constexpr uint8_t kAesSBox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

uint8_t xtime(uint8_t value) {
  return static_cast<uint8_t>((value << 1) ^ ((value & 0x80) != 0 ? 0x1B : 0x00));
}

void aesAddRoundKey(uint8_t state[16], const uint8_t round_key[16]) {
  for (size_t i = 0; i < 16; ++i) {
    state[i] ^= round_key[i];
  }
}

void aesSubBytes(uint8_t state[16]) {
  for (size_t i = 0; i < 16; ++i) {
    state[i] = kAesSBox[state[i]];
  }
}

void aesShiftRows(uint8_t state[16]) {
  uint8_t output[16];
  for (unsigned int row = 0; row < 4; ++row) {
    for (unsigned int column = 0; column < 4; ++column) {
      output[row + 4 * column] = state[row + 4 * ((column + row) % 4)];
    }
  }
  std::memcpy(state, output, sizeof(output));
}

void aesMixColumns(uint8_t state[16]) {
  for (unsigned int column = 0; column < 4; ++column) {
    uint8_t* block = state + 4 * column;
    const uint8_t a0 = block[0];
    const uint8_t a1 = block[1];
    const uint8_t a2 = block[2];
    const uint8_t a3 = block[3];
    block[0] = static_cast<uint8_t>(xtime(a0) ^ xtime(a1) ^ a1 ^ a2 ^ a3);
    block[1] = static_cast<uint8_t>(a0 ^ xtime(a1) ^ xtime(a2) ^ a2 ^ a3);
    block[2] = static_cast<uint8_t>(a0 ^ a1 ^ xtime(a2) ^ xtime(a3) ^ a3);
    block[3] = static_cast<uint8_t>(xtime(a0) ^ a0 ^ a1 ^ a2 ^ xtime(a3));
  }
}

void aesKeyExpansion(const std::array<uint8_t, 16>& key,
                     uint8_t round_keys[17][16]) {
  uint32_t words[44];
  for (size_t i = 0; i < 4; ++i) {
    words[i] = loadBe32(key.data() + 4 * i);
  }

  static constexpr uint8_t kRcon[11] = {
      0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};

  for (size_t i = 4; i < 44; ++i) {
    uint32_t temporary = words[i - 1];
    if (i % 4 == 0) {
      temporary = ((temporary << 8) | (temporary >> 24));
      uint8_t bytes[4];
      storeBe32(temporary, bytes);
      for (uint8_t& byte : bytes) {
        byte = kAesSBox[byte];
      }
      temporary = loadBe32(bytes) ^ (static_cast<uint32_t>(kRcon[i / 4]) << 24);
    }
    words[i] = words[i - 4] ^ temporary;
  }

  for (size_t round = 0; round < 11; ++round) {
    for (size_t word = 0; word < 4; ++word) {
      storeBe32(words[4 * round + word], round_keys[round] + 4 * word);
    }
  }
}

std::array<uint8_t, 16> gf128Multiply(const std::array<uint8_t, 16>& x,
                                       const std::array<uint8_t, 16>& y) {
  std::array<uint8_t, 16> result{};
  std::array<uint8_t, 16> value = y;

  for (unsigned int bit = 0; bit < 128; ++bit) {
    const bool x_bit = (x[bit / 8] & (0x80u >> (bit % 8))) != 0;
    if (x_bit) {
      for (size_t i = 0; i < 16; ++i) {
        result[i] ^= value[i];
      }
    }

    const uint8_t low_bit = static_cast<uint8_t>(value[15] & 0x01u);
    for (size_t i = 15; i > 0; --i) {
      value[i] = static_cast<uint8_t>((value[i] >> 1) | (value[i - 1] << 7));
    }
    value[0] >>= 1;
    if (low_bit != 0) {
      value[0] ^= 0xE1u;
    }
  }
  return result;
}

}  // namespace

std::array<uint8_t, 32> sha256(const uint8_t* data, size_t size) {
  std::vector<uint8_t> message(data, data + size);
  const uint64_t bit_length = static_cast<uint64_t>(size) * 8ULL;
  message.push_back(0x80);
  while (message.size() % 64 != 56) {
    message.push_back(0x00);
  }
  for (int shift = 56; shift >= 0; shift -= 8) {
    message.push_back(static_cast<uint8_t>((bit_length >> shift) & 0xFFu));
  }

  uint32_t hash[8] = {0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
                     0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u};

  for (size_t offset = 0; offset < message.size(); offset += 64) {
    uint32_t schedule[64];
    for (size_t i = 0; i < 16; ++i) {
      schedule[i] = loadBe32(message.data() + offset + 4 * i);
    }
    for (size_t i = 16; i < 64; ++i) {
      const uint32_t x = schedule[i - 15];
      const uint32_t y = schedule[i - 2];
      const uint32_t sigma0 = rotr32(x, 7) ^ rotr32(x, 18) ^ (x >> 3);
      const uint32_t sigma1 = rotr32(y, 17) ^ rotr32(y, 19) ^ (y >> 10);
      schedule[i] = schedule[i - 16] + sigma0 + schedule[i - 7] + sigma1;
    }

    uint32_t a = hash[0];
    uint32_t b = hash[1];
    uint32_t c = hash[2];
    uint32_t d = hash[3];
    uint32_t e = hash[4];
    uint32_t f = hash[5];
    uint32_t g = hash[6];
    uint32_t h = hash[7];

    for (size_t i = 0; i < 64; ++i) {
      const uint32_t sigma1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      const uint32_t choose = (e & f) ^ (~e & g);
      const uint32_t temp1 = h + sigma1 + choose + kSha256K[i] + schedule[i];
      const uint32_t sigma0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t temp2 = sigma0 + majority;
      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    hash[0] += a;
    hash[1] += b;
    hash[2] += c;
    hash[3] += d;
    hash[4] += e;
    hash[5] += f;
    hash[6] += g;
    hash[7] += h;
  }

  std::array<uint8_t, 32> digest{};
  for (size_t i = 0; i < 8; ++i) {
    storeBe32(hash[i], digest.data() + 4 * i);
  }
  return digest;
}

std::array<uint8_t, 32> hmacSha256(const std::vector<uint8_t>& key,
                                   const uint8_t* data, size_t size) {
  std::vector<uint8_t> block_key(64, 0);
  if (key.size() <= 64) {
    std::memcpy(block_key.data(), key.data(), key.size());
  } else {
    const std::array<uint8_t, 32> hashed_key = sha256(key.data(), key.size());
    std::memcpy(block_key.data(), hashed_key.data(), hashed_key.size());
  }

  std::vector<uint8_t> inner_key_pad(64);
  std::vector<uint8_t> outer_key_pad(64);
  for (size_t i = 0; i < 64; ++i) {
    inner_key_pad[i] = static_cast<uint8_t>(block_key[i] ^ 0x36u);
    outer_key_pad[i] = static_cast<uint8_t>(block_key[i] ^ 0x5Cu);
  }

  std::vector<uint8_t> inner_message;
  inner_message.reserve(64 + size);
  inner_message.insert(inner_message.end(), inner_key_pad.begin(), inner_key_pad.end());
  inner_message.insert(inner_message.end(), data, data + size);
  const std::array<uint8_t, 32> inner_digest =
      sha256(inner_message.data(), inner_message.size());

  std::vector<uint8_t> outer_message;
  outer_message.reserve(64 + inner_digest.size());
  outer_message.insert(outer_message.end(), outer_key_pad.begin(), outer_key_pad.end());
  outer_message.insert(outer_message.end(), inner_digest.begin(), inner_digest.end());
  return sha256(outer_message.data(), outer_message.size());
}

std::array<uint8_t, 16> aes128EncryptBlock(const std::array<uint8_t, 16>& key,
                                           const std::array<uint8_t, 16>& block) {
  uint8_t round_keys[17][16] = {};
  aesKeyExpansion(key, round_keys);

  uint8_t state[16];
  std::memcpy(state, block.data(), sizeof(state));
  aesAddRoundKey(state, round_keys[0]);

  for (size_t round = 1; round < 10; ++round) {
    aesSubBytes(state);
    aesShiftRows(state);
    aesMixColumns(state);
    aesAddRoundKey(state, round_keys[round]);
  }

  aesSubBytes(state);
  aesShiftRows(state);
  aesAddRoundKey(state, round_keys[10]);

  std::array<uint8_t, 16> output{};
  std::memcpy(output.data(), state, sizeof(output));
  return output;
}

std::array<uint8_t, 16> aesGmac128(const std::array<uint8_t, 16>& key,
                                    const uint8_t* iv, size_t iv_size,
                                    const uint8_t* authenticated_data,
                                    size_t authenticated_data_size) {
  if (iv == nullptr || iv_size != kAesIvSize) {
    throw std::invalid_argument("AES-GMAC requires a 12-byte IV in this profile");
  }
  if (authenticated_data == nullptr && authenticated_data_size != 0) {
    throw std::invalid_argument("AES-GMAC authenticated data pointer is null");
  }

  const std::array<uint8_t, 16> zero_block{};
  const std::array<uint8_t, 16> hash_subkey = aes128EncryptBlock(key, zero_block);

  std::array<uint8_t, 16> y{};
  size_t offset = 0;
  while (authenticated_data_size - offset >= 16) {
    for (size_t i = 0; i < 16; ++i) {
      y[i] ^= authenticated_data[offset + i];
    }
    y = gf128Multiply(y, hash_subkey);
    offset += 16;
  }

  if (offset < authenticated_data_size) {
    std::array<uint8_t, 16> final_block{};
    const size_t remainder = authenticated_data_size - offset;
    std::memcpy(final_block.data(), authenticated_data + offset, remainder);
    for (size_t i = 0; i < 16; ++i) {
      y[i] ^= final_block[i];
    }
    y = gf128Multiply(y, hash_subkey);
  }

  std::array<uint8_t, 16> length_block{};
  const uint64_t authenticated_bits = static_cast<uint64_t>(authenticated_data_size) * 8ULL;
  for (size_t i = 0; i < 8; ++i) {
    length_block[i] = static_cast<uint8_t>((authenticated_bits >> (56 - 8 * i)) & 0xFFu);
  }
  for (size_t i = 0; i < 16; ++i) {
    y[i] ^= length_block[i];
  }
  y = gf128Multiply(y, hash_subkey);

  std::array<uint8_t, 16> initial_counter{};
  std::memcpy(initial_counter.data(), iv, kAesIvSize);
  initial_counter[15] = 0x01;
  const std::array<uint8_t, 16> encrypted_counter =
      aes128EncryptBlock(key, initial_counter);

  for (size_t i = 0; i < 16; ++i) {
    y[i] ^= encrypted_counter[i];
  }
  return y;
}

bool constantTimeEqual(const uint8_t* left, const uint8_t* right, size_t size) {
  uint8_t difference = 0;
  for (size_t i = 0; i < size; ++i) {
    difference = static_cast<uint8_t>(difference ^ left[i] ^ right[i]);
  }
  return difference == 0;
}

}  // namespace iec62351_6::crypto

#include "ciplus/crypto.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace ciplus::crypto {
namespace {

using RoundKeys = std::array<std::uint8_t, 176>;

constexpr std::array<std::uint8_t, 256> kSbox = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16};

constexpr std::array<std::uint8_t, 256> kInvSbox = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e,
    0x81, 0xf3, 0xd7, 0xfb, 0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87,
    0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb, 0x54, 0x7b, 0x94, 0x32,
    0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49,
    0x6d, 0x8b, 0xd1, 0x25, 0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16,
    0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92, 0x6c, 0x70, 0x48, 0x50,
    0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05,
    0xb8, 0xb3, 0x45, 0x06, 0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02,
    0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b, 0x3a, 0x91, 0x11, 0x41,
    0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8,
    0x1c, 0x75, 0xdf, 0x6e, 0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89,
    0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b, 0xfc, 0x56, 0x3e, 0x4b,
    0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59,
    0x27, 0x80, 0xec, 0x5f, 0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d,
    0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef, 0xa0, 0xe0, 0x3b, 0x4d,
    0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63,
    0x55, 0x21, 0x0c, 0x7d};

inline std::uint8_t xtime(std::uint8_t value) noexcept {
  return static_cast<std::uint8_t>(
      (static_cast<std::uint8_t>(value << 1U)) ^
      ((value & 0x80U) != 0U ? 0x1BU : 0x00U));
}

std::uint8_t multiply(std::uint8_t lhs, std::uint8_t rhs) noexcept {
  std::uint8_t result = 0;
  std::uint8_t left = lhs;
  std::uint8_t right = rhs;
  for (std::size_t bit = 0; bit < 8; ++bit) {
    if ((right & 0x01U) != 0U) {
      result = static_cast<std::uint8_t>(result ^ left);
    }
    const bool high = (left & 0x80U) != 0U;
    left = static_cast<std::uint8_t>(left << 1U);
    if (high) {
      left = static_cast<std::uint8_t>(left ^ 0x1BU);
    }
    right = static_cast<std::uint8_t>(right >> 1U);
  }
  return result;
}

void expand_key(const Block& key, RoundKeys& round_keys) noexcept {
  std::copy(key.begin(), key.end(), round_keys.begin());
  std::uint8_t rcon = 0x01U;
  for (std::size_t index = 16; index < round_keys.size(); index += 4) {
    std::array<std::uint8_t, 4> temp{
        round_keys[index - 4], round_keys[index - 3],
        round_keys[index - 2], round_keys[index - 1]};
    if (index % 16 == 0) {
      const std::uint8_t first = temp[0];
      temp[0] = kSbox[temp[1]];
      temp[1] = kSbox[temp[2]];
      temp[2] = kSbox[temp[3]];
      temp[3] = kSbox[first];
      temp[0] = static_cast<std::uint8_t>(temp[0] ^ rcon);
      rcon = xtime(rcon);
    }
    for (std::size_t offset = 0; offset < 4; ++offset) {
      round_keys[index + offset] =
          static_cast<std::uint8_t>(round_keys[index + offset - 16] ^
                                    temp[offset]);
    }
  }
}

void add_round_key(std::array<std::uint8_t, 16>& state, const RoundKeys& keys,
                   std::size_t round) noexcept {
  for (std::size_t index = 0; index < state.size(); ++index) {
    state[index] =
        static_cast<std::uint8_t>(state[index] ^ keys[round * 16 + index]);
  }
}

void sub_bytes(std::array<std::uint8_t, 16>& state) noexcept {
  for (auto& value : state) {
    value = kSbox[value];
  }
}

void inv_sub_bytes(std::array<std::uint8_t, 16>& state) noexcept {
  for (auto& value : state) {
    value = kInvSbox[value];
  }
}

void shift_rows(std::array<std::uint8_t, 16>& state) noexcept {
  const auto old = state;
  state[1] = old[5];
  state[5] = old[9];
  state[9] = old[13];
  state[13] = old[1];
  state[2] = old[10];
  state[6] = old[14];
  state[10] = old[2];
  state[14] = old[6];
  state[3] = old[15];
  state[7] = old[3];
  state[11] = old[7];
  state[15] = old[11];
}

void inv_shift_rows(std::array<std::uint8_t, 16>& state) noexcept {
  const auto old = state;
  state[1] = old[13];
  state[5] = old[1];
  state[9] = old[5];
  state[13] = old[9];
  state[2] = old[10];
  state[6] = old[14];
  state[10] = old[2];
  state[14] = old[6];
  state[3] = old[7];
  state[7] = old[11];
  state[11] = old[15];
  state[15] = old[3];
}

void mix_columns(std::array<std::uint8_t, 16>& state) noexcept {
  for (std::size_t column = 0; column < 4; ++column) {
    const std::size_t base = column * 4;
    const std::uint8_t s0 = state[base];
    const std::uint8_t s1 = state[base + 1];
    const std::uint8_t s2 = state[base + 2];
    const std::uint8_t s3 = state[base + 3];
    state[base] = static_cast<std::uint8_t>(multiply(s0, 2) ^
                                            multiply(s1, 3) ^ s2 ^ s3);
    state[base + 1] = static_cast<std::uint8_t>(s0 ^ multiply(s1, 2) ^
                                                multiply(s2, 3) ^ s3);
    state[base + 2] = static_cast<std::uint8_t>(s0 ^ s1 ^ multiply(s2, 2) ^
                                                multiply(s3, 3));
    state[base + 3] = static_cast<std::uint8_t>(multiply(s0, 3) ^ s1 ^ s2 ^
                                                multiply(s3, 2));
  }
}

void inv_mix_columns(std::array<std::uint8_t, 16>& state) noexcept {
  for (std::size_t column = 0; column < 4; ++column) {
    const std::size_t base = column * 4;
    const std::uint8_t s0 = state[base];
    const std::uint8_t s1 = state[base + 1];
    const std::uint8_t s2 = state[base + 2];
    const std::uint8_t s3 = state[base + 3];
    state[base] = static_cast<std::uint8_t>(
        multiply(s0, 14) ^ multiply(s1, 11) ^ multiply(s2, 13) ^
        multiply(s3, 9));
    state[base + 1] = static_cast<std::uint8_t>(
        multiply(s0, 9) ^ multiply(s1, 14) ^ multiply(s2, 11) ^
        multiply(s3, 13));
    state[base + 2] = static_cast<std::uint8_t>(
        multiply(s0, 13) ^ multiply(s1, 9) ^ multiply(s2, 14) ^
        multiply(s3, 11));
    state[base + 3] = static_cast<std::uint8_t>(
        multiply(s0, 11) ^ multiply(s1, 13) ^ multiply(s2, 9) ^
        multiply(s3, 14));
  }
}

Block encrypt_with_schedule(const RoundKeys& keys,
                            const Block& input) noexcept {
  std::array<std::uint8_t, 16> state{};
  std::copy(input.begin(), input.end(), state.begin());
  add_round_key(state, keys, 0);
  for (std::size_t round = 1; round < 10; ++round) {
    sub_bytes(state);
    shift_rows(state);
    mix_columns(state);
    add_round_key(state, keys, round);
  }
  sub_bytes(state);
  shift_rows(state);
  add_round_key(state, keys, 10);
  Block output{};
  std::copy(state.begin(), state.end(), output.begin());
  return output;
}

Block decrypt_with_schedule(const RoundKeys& keys,
                            const Block& input) noexcept {
  std::array<std::uint8_t, 16> state{};
  std::copy(input.begin(), input.end(), state.begin());
  add_round_key(state, keys, 10);
  for (std::size_t round = 9; round > 0; --round) {
    inv_shift_rows(state);
    inv_sub_bytes(state);
    add_round_key(state, keys, round);
    inv_mix_columns(state);
  }
  inv_shift_rows(state);
  inv_sub_bytes(state);
  add_round_key(state, keys, 0);
  Block output{};
  std::copy(state.begin(), state.end(), output.begin());
  return output;
}

Block double_block(const Block& input) noexcept {
  Block output{};
  const bool high = (input[0] & 0x80U) != 0U;
  for (std::size_t index = 0; index < input.size(); ++index) {
    output[index] = static_cast<std::uint8_t>(input[index] << 1U);
    if (index + 1 < input.size()) {
      output[index] = static_cast<std::uint8_t>(
          output[index] | static_cast<std::uint8_t>(input[index + 1] >> 7U));
    }
  }
  if (high) {
    output[15] = static_cast<std::uint8_t>(output[15] ^ 0x87U);
  }
  return output;
}

inline std::uint32_t rotate_right(std::uint32_t value,
                                  std::uint32_t count) noexcept {
  return static_cast<std::uint32_t>((value >> count) |
                                    (value << (32U - count)));
}

constexpr std::array<std::uint32_t, 64> kShaConstants = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U, 0x3956C25BU,
    0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U, 0xD807AA98U, 0x12835B01U,
    0x243185BEU, 0x550C7DC3U, 0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U,
    0xC19BF174U, 0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU, 0x983E5152U,
    0xA831C66DU, 0xB00327C8U, 0xBF597FC7U, 0xC6E00BF3U, 0xD5A79147U,
    0x06CA6351U, 0x14292967U, 0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU,
    0x53380D13U, 0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U, 0xD192E819U,
    0xD6990624U, 0xF40E3585U, 0x106AA070U, 0x19A4C116U, 0x1E376C08U,
    0x2748774CU, 0x34B0BCB5U, 0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU,
    0x682E6FF3U, 0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U};

void sha256_compress(std::array<std::uint32_t, 8>& state,
                     const std::uint8_t* block) noexcept {
  std::array<std::uint32_t, 64> words{};
  for (std::size_t index = 0; index < 16; ++index) {
    const std::size_t offset = index * 4;
    words[index] =
        (static_cast<std::uint32_t>(block[offset]) << 24U) |
        (static_cast<std::uint32_t>(block[offset + 1]) << 16U) |
        (static_cast<std::uint32_t>(block[offset + 2]) << 8U) |
        static_cast<std::uint32_t>(block[offset + 3]);
  }
  for (std::size_t index = 16; index < 64; ++index) {
    const std::uint32_t s0 =
        rotate_right(words[index - 15], 7U) ^
        rotate_right(words[index - 15], 18U) ^
        (words[index - 15] >> 3U);
    const std::uint32_t s1 =
        rotate_right(words[index - 2], 17U) ^
        rotate_right(words[index - 2], 19U) ^
        (words[index - 2] >> 10U);
    words[index] = static_cast<std::uint32_t>(
        words[index - 16] + s0 + words[index - 7] + s1);
  }

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];
  std::uint32_t f = state[5];
  std::uint32_t g = state[6];
  std::uint32_t h = state[7];

  for (std::size_t index = 0; index < 64; ++index) {
    const std::uint32_t s1 =
        rotate_right(e, 6U) ^ rotate_right(e, 11U) ^ rotate_right(e, 25U);
    const std::uint32_t choose = (e & f) ^ ((~e) & g);
    const std::uint32_t temp1 = static_cast<std::uint32_t>(
        h + s1 + choose + kShaConstants[index] + words[index]);
    const std::uint32_t s0 =
        rotate_right(a, 2U) ^ rotate_right(a, 13U) ^ rotate_right(a, 22U);
    const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t temp2 = static_cast<std::uint32_t>(s0 + majority);

    h = g;
    g = f;
    f = e;
    e = static_cast<std::uint32_t>(d + temp1);
    d = c;
    c = b;
    b = a;
    a = static_cast<std::uint32_t>(temp1 + temp2);
  }

  state[0] = static_cast<std::uint32_t>(state[0] + a);
  state[1] = static_cast<std::uint32_t>(state[1] + b);
  state[2] = static_cast<std::uint32_t>(state[2] + c);
  state[3] = static_cast<std::uint32_t>(state[3] + d);
  state[4] = static_cast<std::uint32_t>(state[4] + e);
  state[5] = static_cast<std::uint32_t>(state[5] + f);
  state[6] = static_cast<std::uint32_t>(state[6] + g);
  state[7] = static_cast<std::uint32_t>(state[7] + h);
}

}  // namespace

void secure_zero(void* data, std::size_t size) noexcept {
  if (data == nullptr) {
    return;
  }
  volatile std::uint8_t* pointer = static_cast<volatile std::uint8_t*>(data);
  for (std::size_t index = 0; index < size; ++index) {
    pointer[index] = 0;
  }
}

void secure_zero(Bytes& data) noexcept {
  secure_zero(data.data(), data.size());
}

void aes128_encrypt_block(const Block& key, const Block& input,
                          Block& output) noexcept {
  RoundKeys round_keys{};
  expand_key(key, round_keys);
  output = encrypt_with_schedule(round_keys, input);
  secure_zero(round_keys);
}

void aes128_decrypt_block(const Block& key, const Block& input,
                          Block& output) noexcept {
  RoundKeys round_keys{};
  expand_key(key, round_keys);
  output = decrypt_with_schedule(round_keys, input);
  secure_zero(round_keys);
}

Status aes128_cbc_encrypt(const Block& key, const Block& iv,
                          const std::uint8_t* input, std::size_t size,
                          Bytes& output) {
  output.clear();
  if (size % 16 != 0 || (size != 0 && input == nullptr)) {
    return Status(Error::invalid_argument);
  }

  RoundKeys round_keys{};
  expand_key(key, round_keys);
  Block chain = iv;
  output.reserve(size);
  for (std::size_t offset = 0; offset < size; offset += 16) {
    Block block{};
    for (std::size_t index = 0; index < block.size(); ++index) {
      block[index] =
          static_cast<std::uint8_t>(input[offset + index] ^ chain[index]);
    }
    chain = encrypt_with_schedule(round_keys, block);
    output.insert(output.end(), chain.begin(), chain.end());
  }
  secure_zero(round_keys);
  return Status::ok();
}

Status aes128_cbc_decrypt(const Block& key, const Block& iv,
                          const std::uint8_t* input, std::size_t size,
                          Bytes& output) {
  output.clear();
  if (size % 16 != 0 || (size != 0 && input == nullptr)) {
    return Status(Error::invalid_argument);
  }

  RoundKeys round_keys{};
  expand_key(key, round_keys);
  Block chain = iv;
  Bytes plaintext;
  plaintext.reserve(size);
  for (std::size_t offset = 0; offset < size; offset += 16) {
    Block cipher_block{};
    std::copy(input + offset, input + offset + 16, cipher_block.begin());
    const Block decrypted = decrypt_with_schedule(round_keys, cipher_block);
    Block block{};
    for (std::size_t index = 0; index < block.size(); ++index) {
      block[index] =
          static_cast<std::uint8_t>(decrypted[index] ^ chain[index]);
    }
    plaintext.insert(plaintext.end(), block.begin(), block.end());
    chain = cipher_block;
  }
  secure_zero(round_keys);
  output.swap(plaintext);
  secure_zero(plaintext);
  return Status::ok();
}

Block aes128_cmac(const Block& key, const std::uint8_t* data,
                  std::size_t size) noexcept {
  if (data == nullptr && size != 0) {
    return Block{};
  }
  if (size > std::numeric_limits<std::size_t>::max() - 15U) {
    return Block{};
  }

  RoundKeys round_keys{};
  expand_key(key, round_keys);

  Block zero{};
  Block subkey1 = double_block(encrypt_with_schedule(round_keys, zero));
  Block subkey2 = double_block(subkey1);

  const std::size_t block_count = size == 0 ? 1 : (size + 15) / 16;
  const bool complete_last = size != 0 && size % 16 == 0;
  Block chain{};

  for (std::size_t block_index = 0; block_index < block_count - 1;
       ++block_index) {
    Block block{};
    std::copy(data + block_index * 16, data + block_index * 16 + 16,
              block.begin());
    for (std::size_t index = 0; index < block.size(); ++index) {
      block[index] = static_cast<std::uint8_t>(block[index] ^ chain[index]);
    }
    chain = encrypt_with_schedule(round_keys, block);
  }

  Block last{};
  const std::size_t last_offset = (block_count - 1) * 16;
  const std::size_t remaining = size - last_offset;
  if (remaining != 0) {
    std::copy(data + last_offset, data + size, last.begin());
  }
  if (!complete_last) {
    last[remaining] = 0x80U;
  }
  const Block& subkey = complete_last ? subkey1 : subkey2;
  for (std::size_t index = 0; index < last.size(); ++index) {
    last[index] =
        static_cast<std::uint8_t>(last[index] ^ subkey[index] ^ chain[index]);
  }
  Block tag = encrypt_with_schedule(round_keys, last);

  secure_zero(round_keys);
  secure_zero(subkey1);
  secure_zero(subkey2);
  secure_zero(chain);
  secure_zero(last);
  return tag;
}

Digest256 sha256(const std::uint8_t* data, std::size_t size) noexcept {
  if (data == nullptr && size != 0) {
    return Digest256{};
  }
  std::array<std::uint32_t, 8> state = {
      0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
      0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U};

  if (size > (std::numeric_limits<std::uint64_t>::max() / 8U)) {
    return Digest256{};
  }
  const std::uint64_t bit_length = static_cast<std::uint64_t>(size) * 8U;

  Bytes padded;
  if (data != nullptr && size != 0) {
    padded.insert(padded.end(), data, data + size);
  }
  padded.push_back(0x80U);
  while (padded.size() % 64 != 56) {
    padded.push_back(0x00U);
  }
  for (std::size_t shift = 0; shift < 8; ++shift) {
    const std::uint8_t byte = static_cast<std::uint8_t>(
        bit_length >> (56U - static_cast<std::uint32_t>(shift) * 8U));
    padded.push_back(byte);
  }

  for (std::size_t offset = 0; offset < padded.size(); offset += 64) {
    sha256_compress(state, padded.data() + offset);
  }

  Digest256 digest{};
  for (std::size_t word = 0; word < state.size(); ++word) {
    digest[word * 4] =
        static_cast<std::uint8_t>(state[word] >> 24U);
    digest[word * 4 + 1] =
        static_cast<std::uint8_t>(state[word] >> 16U);
    digest[word * 4 + 2] =
        static_cast<std::uint8_t>(state[word] >> 8U);
    digest[word * 4 + 3] = static_cast<std::uint8_t>(state[word]);
  }
  secure_zero(state);
  secure_zero(padded);
  return digest;
}

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t size) noexcept {
  if (lhs == nullptr || rhs == nullptr) {
    return false;
  }
  volatile std::uint8_t difference = 0;
  for (std::size_t index = 0; index < size; ++index) {
    difference = static_cast<std::uint8_t>(difference | (lhs[index] ^ rhs[index]));
  }
  return difference == 0;
}

Status derive_sac_keys(const Bytes& ks, const Bytes& akh,
                       const Block& n_host, const Block& n_cicam,
                       DerivedKeys& output) {
  output = {};
  if (ks.size() != 16 || akh.empty()) {
    return Status(Error::invalid_argument);
  }

  Block key{};
  std::copy(ks.begin(), ks.end(), key.begin());
  static constexpr char kSekLabel[] = "CIPLUS-SEK";

  Bytes material;
  material.reserve(10 + akh.size() + 32);
  material.insert(material.end(), kSekLabel, kSekLabel + 10);
  material.insert(material.end(), akh.begin(), akh.end());
  material.insert(material.end(), n_host.begin(), n_host.end());
  material.insert(material.end(), n_cicam.begin(), n_cicam.end());
  output.sek = aes128_cmac(key, material.data(), material.size());

  material[8] = static_cast<std::uint8_t>('A');
  output.sak = aes128_cmac(key, material.data(), material.size());

  secure_zero(material);
  secure_zero(key);
  return Status::ok();
}

}  // namespace ciplus::crypto

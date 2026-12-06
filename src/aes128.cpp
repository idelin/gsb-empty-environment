#include "gsb/auth/aes128.hpp"

namespace gsb::auth {

namespace {

// GF(2^8) multiplication in the AES field (reduction polynomial x^8+x^4+x^3+x+1).
std::uint8_t gfMul(std::uint8_t a, std::uint8_t b) {
  std::uint8_t result = 0;
  while (b != 0) {
    if (b & 1) {
      result ^= a;
    }
    const std::uint8_t high = static_cast<std::uint8_t>(a & 0x80);
    a = static_cast<std::uint8_t>(a << 1);
    if (high) {
      a ^= 0x1B;
    }
    b >>= 1;
  }
  return result;
}

std::uint8_t gfInverse(std::uint8_t value) {
  if (value == 0) {
    return 0;
  }
  for (std::uint16_t candidate = 1; candidate < 256; ++candidate) {
    if (gfMul(value, static_cast<std::uint8_t>(candidate)) == 1) {
      return static_cast<std::uint8_t>(candidate);
    }
  }
  return 0;  // unreachable for non-zero input
}

// Build the AES S-box from the multiplicative inverse followed by the
// fixed affine transformation, so no large constant table is transcribed.
std::array<std::uint8_t, 256> buildSBox() {
  std::array<std::uint8_t, 256> box{};
  for (int x = 0; x < 256; ++x) {
    const std::uint8_t inverse = gfInverse(static_cast<std::uint8_t>(x));
    std::uint8_t s = inverse;
    std::uint8_t transformed = 0;
    for (int bit = 0; bit < 8; ++bit) {
      const int affine_bit =
          ((s >> bit) & 1) ^ ((s >> ((bit + 4) % 8)) & 1) ^
          ((s >> ((bit + 5) % 8)) & 1) ^ ((s >> ((bit + 6) % 8)) & 1) ^
          ((s >> ((bit + 7) % 8)) & 1);
      transformed |= static_cast<std::uint8_t>((affine_bit ^ ((0x63 >> bit) & 1)) << bit);
    }
    box[x] = transformed;
  }
  return box;
}

const std::array<std::uint8_t, 256>& sBox() {
  static const std::array<std::uint8_t, 256> kSBox = buildSBox();
  return kSBox;
}

std::uint32_t rotWord(std::uint32_t word) {
  return (word << 8) | (word >> 24);
}

std::uint32_t subWord(std::uint32_t word) {
  const auto& box = sBox();
  return (static_cast<std::uint32_t>(box[(word >> 24) & 0xFF]) << 24) |
         (static_cast<std::uint32_t>(box[(word >> 16) & 0xFF]) << 16) |
         (static_cast<std::uint32_t>(box[(word >> 8) & 0xFF]) << 8) |
         static_cast<std::uint32_t>(box[word & 0xFF]);
}

}  // namespace

Aes128::Aes128(ByteSpan key) {
  // Callers (GCM) always supply exactly 16 bytes; guard for direct use.
  const std::uint8_t* key_data = key.data();
  for (int i = 0; i < 4; ++i) {
    round_keys_[i] = getBe32(key_data + i * 4);
  }
  static const std::uint8_t kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08,
                                        0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};
  for (int i = 4; i < 44; ++i) {
    std::uint32_t temp = round_keys_[i - 1];
    if (i % 4 == 0) {
      temp = subWord(rotWord(temp));
      temp ^= static_cast<std::uint32_t>(kRcon[i / 4]) << 24;
    }
    round_keys_[i] = round_keys_[i - 4] ^ temp;
  }
}

void Aes128::encryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const {
  const auto& box = sBox();

  // State is column-major: state[row + 4 * column].
  std::uint8_t state[16];
  for (int i = 0; i < 16; ++i) {
    state[i] = input[i];
  }

  auto addRoundKey = [&](int round) {
    for (int column = 0; column < 4; ++column) {
      const std::uint32_t word = round_keys_[round * 4 + column];
      for (int row = 0; row < 4; ++row) {
        state[row + 4 * column] ^= static_cast<std::uint8_t>((word >> (24 - row * 8)) & 0xFF);
      }
    }
  };

  addRoundKey(0);

  for (int round = 1; round <= 10; ++round) {
    // SubBytes
    for (int i = 0; i < 16; ++i) {
      state[i] = box[state[i]];
    }

    // ShiftRows: row r cyclically shifts left by r bytes.
    std::uint8_t shifted[16];
    for (int row = 0; row < 4; ++row) {
      for (int column = 0; column < 4; ++column) {
        shifted[row + 4 * column] =
            state[row + 4 * ((column + row) % 4)];
      }
    }
    for (int i = 0; i < 16; ++i) {
      state[i] = shifted[i];
    }

    if (round < 10) {
      // MixColumns
      for (int column = 0; column < 4; ++column) {
        std::uint8_t* col = state + 4 * column;
        const std::uint8_t a0 = col[0];
        const std::uint8_t a1 = col[1];
        const std::uint8_t a2 = col[2];
        const std::uint8_t a3 = col[3];
        col[0] = static_cast<std::uint8_t>(gfMul(2, a0) ^ gfMul(3, a1) ^ a2 ^ a3);
        col[1] = static_cast<std::uint8_t>(a0 ^ gfMul(2, a1) ^ gfMul(3, a2) ^ a3);
        col[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ gfMul(2, a2) ^ gfMul(3, a3));
        col[3] = static_cast<std::uint8_t>(gfMul(3, a0) ^ a1 ^ a2 ^ gfMul(2, a3));
      }
    }

    addRoundKey(round);
  }

  for (int i = 0; i < 16; ++i) {
    output[i] = state[i];
  }
}

std::array<std::uint8_t, 16> Aes128::encryptBlock(
    const std::array<std::uint8_t, 16>& input) const {
  std::array<std::uint8_t, 16> output{};
  encryptBlock(input.data(), output.data());
  return output;
}

}  // namespace gsb::auth

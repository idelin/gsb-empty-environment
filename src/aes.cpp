#include "dukpt_aes/aes.hpp"

#include "dukpt_aes/error.hpp"

#include <algorithm>
#include <cstring>

namespace dukpt {

namespace {

constexpr Byte kSBox[256] = {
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

constexpr Byte kInverseSBox[256] = {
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

constexpr Byte kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10,
                           0x20, 0x40, 0x80, 0x1b, 0x36};

Byte xtime(Byte value) {
  return static_cast<Byte>((value << 1) ^ ((value & 0x80) ? 0x1b : 0x00));
}

Byte multiply(Byte left, Byte right) {
  Byte result = 0;
  Byte current = left;
  while (right != 0) {
    if (right & 1) result ^= current;
    current = xtime(current);
    right >>= 1;
  }
  return result;
}

void sub_bytes(std::array<Byte, 16>& state) {
  for (Byte& value : state) value = kSBox[value];
}

void inverse_sub_bytes(std::array<Byte, 16>& state) {
  for (Byte& value : state) value = kInverseSBox[value];
}

void shift_rows(std::array<Byte, 16>& state) {
  const std::array<Byte, 16> original = state;
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 4; ++column) {
      state[row + 4 * column] = original[row + 4 * ((column + row) % 4)];
    }
  }
}

void inverse_shift_rows(std::array<Byte, 16>& state) {
  const std::array<Byte, 16> original = state;
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 4; ++column) {
      state[row + 4 * column] =
          original[row + 4 * ((column - row + 4) % 4)];
    }
  }
}

void mix_columns(std::array<Byte, 16>& state) {
  for (int column = 0; column < 4; ++column) {
    Byte* block = state.data() + 4 * column;
    const Byte a0 = block[0];
    const Byte a1 = block[1];
    const Byte a2 = block[2];
    const Byte a3 = block[3];
    block[0] = static_cast<Byte>(multiply(a0, 2) ^ multiply(a1, 3) ^ a2 ^ a3);
    block[1] = static_cast<Byte>(a0 ^ multiply(a1, 2) ^ multiply(a2, 3) ^ a3);
    block[2] = static_cast<Byte>(a0 ^ a1 ^ multiply(a2, 2) ^ multiply(a3, 3));
    block[3] = static_cast<Byte>(multiply(a0, 3) ^ a1 ^ a2 ^ multiply(a3, 2));
  }
}

void inverse_mix_columns(std::array<Byte, 16>& state) {
  for (int column = 0; column < 4; ++column) {
    Byte* block = state.data() + 4 * column;
    const Byte a0 = block[0];
    const Byte a1 = block[1];
    const Byte a2 = block[2];
    const Byte a3 = block[3];
    block[0] = static_cast<Byte>(multiply(a0, 14) ^ multiply(a1, 11) ^
                                multiply(a2, 13) ^ multiply(a3, 9));
    block[1] = static_cast<Byte>(multiply(a0, 9) ^ multiply(a1, 14) ^
                                multiply(a2, 11) ^ multiply(a3, 13));
    block[2] = static_cast<Byte>(multiply(a0, 13) ^ multiply(a1, 9) ^
                                multiply(a2, 14) ^ multiply(a3, 11));
    block[3] = static_cast<Byte>(multiply(a0, 11) ^ multiply(a1, 13) ^
                                multiply(a2, 9) ^ multiply(a3, 14));
  }
}

void add_round_key(std::array<Byte, 16>& state, const Byte* round_key) {
  for (std::size_t i = 0; i < 16; ++i) state[i] ^= round_key[i];
}

}  // namespace

Aes::Aes(ByteView key) {
  if (key.size() != 16 && key.size() != 24 && key.size() != 32) {
    throw DukptError(ErrorCode::InvalidKeyLength,
                     "AES key must be 16, 24, or 32 bytes");
  }

  const int key_bytes = static_cast<int>(key.size());
  const int key_words = key_bytes / 4;
  rounds_ = key_words + 6;
  const int round_key_bytes = 16 * (rounds_ + 1);

  std::memcpy(round_keys_.data(), key.data(), static_cast<std::size_t>(key_bytes));

  Byte temporary[4];
  for (int offset = key_bytes; offset < round_key_bytes; offset += 4) {
    temporary[0] = round_keys_[offset - 4];
    temporary[1] = round_keys_[offset - 3];
    temporary[2] = round_keys_[offset - 2];
    temporary[3] = round_keys_[offset - 1];

    if (offset % key_bytes == 0) {
      const Byte rotated = temporary[0];
      temporary[0] = kSBox[temporary[1]];
      temporary[1] = kSBox[temporary[2]];
      temporary[2] = kSBox[temporary[3]];
      temporary[3] = kSBox[rotated];
      const int rcon_index = offset / key_bytes;
      temporary[0] ^= kRcon[rcon_index];
    } else if (key_bytes == 32 && offset % 32 == 16) {
      for (Byte& value : temporary) value = kSBox[value];
    }

    for (int i = 0; i < 4; ++i) {
      round_keys_[offset + i] =
          static_cast<Byte>(round_keys_[offset - key_bytes + i] ^ temporary[i]);
    }
  }
}

void Aes::encrypt_block(const Byte input[BLOCK_SIZE], Byte output[BLOCK_SIZE]) const {
  std::array<Byte, 16> state{};
  std::memcpy(state.data(), input, BLOCK_SIZE);

  add_round_key(state, round_keys_.data());
  for (int round = 1; round < rounds_; ++round) {
    sub_bytes(state);
    shift_rows(state);
    mix_columns(state);
    add_round_key(state, round_keys_.data() + round * 16);
  }
  sub_bytes(state);
  shift_rows(state);
  add_round_key(state, round_keys_.data() + rounds_ * 16);

  std::memcpy(output, state.data(), BLOCK_SIZE);
}

void Aes::decrypt_block(const Byte input[BLOCK_SIZE], Byte output[BLOCK_SIZE]) const {
  std::array<Byte, 16> state{};
  std::memcpy(state.data(), input, BLOCK_SIZE);

  add_round_key(state, round_keys_.data() + rounds_ * 16);
  for (int round = rounds_ - 1; round >= 1; --round) {
    inverse_shift_rows(state);
    inverse_sub_bytes(state);
    add_round_key(state, round_keys_.data() + round * 16);
    inverse_mix_columns(state);
  }
  inverse_shift_rows(state);
  inverse_sub_bytes(state);
  add_round_key(state, round_keys_.data());

  std::memcpy(output, state.data(), BLOCK_SIZE);
}

Bytes aes_ecb_encrypt_blocks(ByteView key, ByteView plaintext) {
  if (plaintext.size() == 0 || plaintext.size() % Aes::BLOCK_SIZE != 0) {
    throw DukptError(ErrorCode::InvalidArgument,
                     "ECB block input must be a non-empty multiple of 16 bytes");
  }
  Aes cipher(key);
  Bytes result(plaintext.size());
  for (std::size_t offset = 0; offset < plaintext.size(); offset += Aes::BLOCK_SIZE) {
    cipher.encrypt_block(plaintext.data() + offset, result.data() + offset);
  }
  return result;
}

Bytes aes_ecb_decrypt_blocks(ByteView key, ByteView ciphertext) {
  if (ciphertext.size() == 0 || ciphertext.size() % Aes::BLOCK_SIZE != 0) {
    throw DukptError(ErrorCode::InvalidArgument,
                     "ECB block input must be a non-empty multiple of 16 bytes");
  }
  Aes cipher(key);
  Bytes result(ciphertext.size());
  for (std::size_t offset = 0; offset < ciphertext.size(); offset += Aes::BLOCK_SIZE) {
    cipher.decrypt_block(ciphertext.data() + offset, result.data() + offset);
  }
  return result;
}

Bytes pkcs7_pad(ByteView data, std::size_t block_size) {
  if (block_size == 0 || block_size > 255) {
    throw DukptError(ErrorCode::InvalidArgument, "invalid PKCS#7 block size");
  }
  const Byte padding = static_cast<Byte>(block_size - (data.size() % block_size));
  Bytes result;
  result.reserve(data.size() + padding);
  result.insert(result.end(), data.data(), data.data() + data.size());
  result.insert(result.end(), padding, padding);
  return result;
}

Bytes pkcs7_unpad(ByteView data, std::size_t block_size) {
  if (data.empty() || data.size() % block_size != 0) {
    throw DukptError(ErrorCode::PaddingError, "ciphertext is not block aligned");
  }
  const Byte padding = data[data.size() - 1];
  if (padding == 0 || static_cast<std::size_t>(padding) > block_size) {
    throw DukptError(ErrorCode::PaddingError, "invalid PKCS#7 padding");
  }
  for (std::size_t i = data.size() - padding; i < data.size(); ++i) {
    if (data[i] != padding) {
      throw DukptError(ErrorCode::PaddingError, "invalid PKCS#7 padding bytes");
    }
  }
  return Bytes(data.data(), data.data() + data.size() - padding);
}

Bytes aes_ecb_encrypt_pkcs7(ByteView key, ByteView plaintext) {
  return aes_ecb_encrypt_blocks(key, pkcs7_pad(plaintext));
}

Bytes aes_ecb_decrypt_pkcs7(ByteView key, ByteView ciphertext) {
  return pkcs7_unpad(aes_ecb_decrypt_blocks(key, ciphertext));
}

Bytes aes_cbc_encrypt(ByteView key, ByteView iv, ByteView plaintext, Padding padding) {
  if (iv.size() != Aes::BLOCK_SIZE) {
    throw DukptError(ErrorCode::InvalidArgument, "CBC IV must be 16 bytes");
  }
  Bytes padded = padding == Padding::Pkcs7 ? pkcs7_pad(plaintext)
                                           : Bytes(plaintext.data(), plaintext.data() + plaintext.size());
  if (padded.size() % Aes::BLOCK_SIZE != 0) {
    throw DukptError(ErrorCode::InvalidArgument, "CBC plaintext must be block aligned with Padding::None");
  }

  Aes cipher(key);
  Bytes result(padded.size());
  Byte previous[Aes::BLOCK_SIZE];
  std::memcpy(previous, iv.data(), Aes::BLOCK_SIZE);

  for (std::size_t offset = 0; offset < padded.size(); offset += Aes::BLOCK_SIZE) {
    Byte block[Aes::BLOCK_SIZE];
    for (int i = 0; i < 16; ++i) block[i] = static_cast<Byte>(padded[offset + i] ^ previous[i]);
    cipher.encrypt_block(block, result.data() + offset);
    std::memcpy(previous, result.data() + offset, Aes::BLOCK_SIZE);
  }
  return result;
}

Bytes aes_cbc_decrypt(ByteView key, ByteView iv, ByteView ciphertext, Padding padding) {
  if (iv.size() != Aes::BLOCK_SIZE) {
    throw DukptError(ErrorCode::InvalidArgument, "CBC IV must be 16 bytes");
  }
  if (ciphertext.empty() || ciphertext.size() % Aes::BLOCK_SIZE != 0) {
    throw DukptError(ErrorCode::InvalidArgument, "CBC ciphertext must be non-empty and block aligned");
  }

  Aes cipher(key);
  Bytes plaintext(ciphertext.size());
  Byte previous[Aes::BLOCK_SIZE];
  std::memcpy(previous, iv.data(), Aes::BLOCK_SIZE);

  for (std::size_t offset = 0; offset < ciphertext.size(); offset += Aes::BLOCK_SIZE) {
    Byte decrypted[Aes::BLOCK_SIZE];
    cipher.decrypt_block(ciphertext.data() + offset, decrypted);
    for (int i = 0; i < 16; ++i) {
      plaintext[offset + i] = static_cast<Byte>(decrypted[i] ^ previous[i]);
      previous[i] = ciphertext[offset + i];
    }
  }

  if (padding == Padding::Pkcs7) return pkcs7_unpad(plaintext);
  return plaintext;
}

}  // namespace dukpt

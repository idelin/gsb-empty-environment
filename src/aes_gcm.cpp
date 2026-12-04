#include "bpsec/aes_gcm.h"

#include <cstring>

namespace bpsec {
namespace {

constexpr std::uint8_t kSbox[256] = {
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

std::uint8_t xtime(std::uint8_t x) {
  return static_cast<std::uint8_t>((x << 1) ^ ((x >> 7) * 0x1B));
}

void keyExpansion(const std::uint8_t key[16], std::uint8_t roundKeys[176]) {
  std::memcpy(roundKeys, key, 16);
  std::uint8_t rcon = 1;
  for (int i = 16; i < 176; i += 4) {
    std::uint8_t temp[4] = {roundKeys[i - 4], roundKeys[i - 3],
                            roundKeys[i - 2], roundKeys[i - 1]};
    int wordIndex = i / 4;
    if (wordIndex % 4 == 0) {
      std::uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
      for (int j = 0; j < 4; ++j) temp[j] = kSbox[rotated[j]];
      temp[0] ^= rcon;
      rcon = xtime(rcon);
    }
    for (int j = 0; j < 4; ++j) roundKeys[i + j] = roundKeys[i - 16 + j] ^ temp[j];
  }
}

void addRoundKey(std::uint8_t state[16], const std::uint8_t* roundKey) {
  for (int i = 0; i < 16; ++i) state[i] ^= roundKey[i];
}

void subBytes(std::uint8_t state[16]) {
  for (int i = 0; i < 16; ++i) state[i] = kSbox[state[i]];
}

void shiftRows(std::uint8_t state[16]) {
  std::uint8_t original[16];
  std::memcpy(original, state, 16);
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      state[r + 4 * c] = original[r + 4 * ((c + r) % 4)];
    }
  }
}

void mixColumns(std::uint8_t state[16]) {
  for (int c = 0; c < 4; ++c) {
    std::uint8_t* col = state + 4 * c;
    std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
    std::uint8_t t = static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
    std::uint8_t u = a0;
    col[0] = static_cast<std::uint8_t>(a0 ^ t ^ xtime(static_cast<std::uint8_t>(a0 ^ a1)));
    col[1] = static_cast<std::uint8_t>(a1 ^ t ^ xtime(static_cast<std::uint8_t>(a1 ^ a2)));
    col[2] = static_cast<std::uint8_t>(a2 ^ t ^ xtime(static_cast<std::uint8_t>(a2 ^ a3)));
    col[3] = static_cast<std::uint8_t>(a3 ^ t ^ xtime(static_cast<std::uint8_t>(a3 ^ u)));
  }
}

void incCounter32(std::uint8_t counter[16]) {
  for (int i = 15; i >= 12; --i) {
    if (++counter[i] != 0) break;
  }
}

void aes128EncryptBlockWithKeys(const std::uint8_t roundKeys[176],
                                const std::uint8_t input[16], std::uint8_t output[16]);

// GHASH multiplication in the GCM bit/byte convention (R = 0xe1 << 120).
void ghashMultiply(const std::uint8_t x[16], const std::uint8_t y[16], std::uint8_t z[16]) {
  std::uint8_t result[16] = {0};
  std::uint8_t value[16];
  std::memcpy(value, y, 16);
  for (int bit = 0; bit < 128; ++bit) {
    if ((x[bit >> 3] >> (7 - (bit & 7))) & 1) {
      for (int i = 0; i < 16; ++i) result[i] ^= value[i];
    }
    std::uint8_t shiftedOut = value[15] & 1;
    std::uint8_t carry = 0;
    for (int i = 0; i < 16; ++i) {
      std::uint8_t nextCarry = static_cast<std::uint8_t>(value[i] & 1);
      value[i] = static_cast<std::uint8_t>((value[i] >> 1) | (carry << 7));
      carry = nextCarry;
    }
    if (shiftedOut) value[0] ^= 0xe1;
  }
  std::memcpy(z, result, 16);
}

Bytes ghash(const std::uint8_t h[16], ByteView aad, ByteView ciphertext) {
  std::uint8_t y[16] = {0};
  auto multiplyBlock = [&](const std::uint8_t block[16]) {
    for (int i = 0; i < 16; ++i) y[i] ^= block[i];
    std::uint8_t next[16];
    ghashMultiply(y, h, next);
    std::memcpy(y, next, 16);
  };

  std::size_t offset = 0;
  while (offset + 16 <= aad.len) {
    multiplyBlock(aad.ptr + offset);
    offset += 16;
  }
  if (offset < aad.len) {
    std::uint8_t padded[16] = {0};
    std::memcpy(padded, aad.ptr + offset, aad.len - offset);
    multiplyBlock(padded);
  }

  offset = 0;
  while (offset + 16 <= ciphertext.len) {
    multiplyBlock(ciphertext.ptr + offset);
    offset += 16;
  }
  if (offset < ciphertext.len) {
    std::uint8_t padded[16] = {0};
    std::memcpy(padded, ciphertext.ptr + offset, ciphertext.len - offset);
    multiplyBlock(padded);
  }

  std::uint8_t lengthBlock[16] = {0};
  std::uint64_t aadBits = static_cast<std::uint64_t>(aad.len) * 8ULL;
  std::uint64_t ctBits = static_cast<std::uint64_t>(ciphertext.len) * 8ULL;
  for (int i = 0; i < 8; ++i) {
    lengthBlock[i] = static_cast<std::uint8_t>((aadBits >> (56 - 8 * i)) & 0xFF);
    lengthBlock[8 + i] = static_cast<std::uint8_t>((ctBits >> (56 - 8 * i)) & 0xFF);
  }
  multiplyBlock(lengthBlock);
  return Bytes(y, y + 16);
}

void cryptCtr(const std::uint8_t roundKeys[176], const std::uint8_t j0[16],
              ByteView input, Bytes& output) {
  output.resize(input.len);
  std::uint8_t counter[16];
  std::memcpy(counter, j0, 16);
  incCounter32(counter);
  std::size_t offset = 0;
  while (offset < input.len) {
    std::uint8_t keystream[16];
    aes128EncryptBlockWithKeys(roundKeys, counter, keystream);
    std::size_t block = input.len - offset;
    if (block > 16) block = 16;
    for (std::size_t i = 0; i < block; ++i)
      output[offset + i] = static_cast<std::uint8_t>(input.ptr[offset + i] ^ keystream[i]);
    offset += block;
    incCounter32(counter);
  }
}

void aes128EncryptBlockWithKeys(const std::uint8_t roundKeys[176],
                                const std::uint8_t input[16], std::uint8_t output[16]) {
  std::uint8_t state[16];
  std::memcpy(state, input, 16);
  addRoundKey(state, roundKeys);
  for (int round = 1; round <= 9; ++round) {
    subBytes(state);
    shiftRows(state);
    mixColumns(state);
    addRoundKey(state, roundKeys + round * 16);
  }
  subBytes(state);
  shiftRows(state);
  addRoundKey(state, roundKeys + 160);
  std::memcpy(output, state, 16);
}

}  // namespace

void aes128EncryptBlock(const std::uint8_t key[16],
                        const std::uint8_t input[16],
                        std::uint8_t output[16]) {
  std::uint8_t roundKeys[176];
  keyExpansion(key, roundKeys);
  aes128EncryptBlockWithKeys(roundKeys, input, output);
}

GcmResult aes128GcmEncrypt(ByteView keyView, ByteView iv, ByteView aad, ByteView plaintext) {
  if (keyView.len != 16) throw std::invalid_argument("AES-128 requires a 16-byte key");
  if (iv.len != 12) throw std::invalid_argument("AES-128-GCM engine requires a 12-byte IV");

  std::uint8_t roundKeys[176];
  keyExpansion(keyView.ptr, roundKeys);

  std::uint8_t zero[16] = {0};
  std::uint8_t h[16];
  aes128EncryptBlockWithKeys(roundKeys, zero, h);

  std::uint8_t j0[16] = {0};
  std::memcpy(j0, iv.ptr, 12);
  j0[15] = 1;

  GcmResult result;
  cryptCtr(roundKeys, j0, plaintext, result.ciphertext);

  Bytes s = ghash(h, aad, ByteView(result.ciphertext));
  std::uint8_t encryptedJ0[16];
  aes128EncryptBlockWithKeys(roundKeys, j0, encryptedJ0);
  result.tag.resize(16);
  for (int i = 0; i < 16; ++i) result.tag[i] = static_cast<std::uint8_t>(s[i] ^ encryptedJ0[i]);
  return result;
}

bool aes128GcmDecrypt(ByteView keyView, ByteView iv, ByteView aad,
                      ByteView ciphertext, ByteView tag, Bytes& plaintextOut) {
  if (keyView.len != 16 || iv.len != 12 || tag.len != 16) return false;

  std::uint8_t roundKeys[176];
  keyExpansion(keyView.ptr, roundKeys);

  std::uint8_t zero[16] = {0};
  std::uint8_t h[16];
  aes128EncryptBlockWithKeys(roundKeys, zero, h);

  Bytes expectedTagBytes = ghash(h, aad, ciphertext);
  std::uint8_t j0[16] = {0};
  std::memcpy(j0, iv.ptr, 12);
  j0[15] = 1;
  std::uint8_t encryptedJ0[16];
  aes128EncryptBlockWithKeys(roundKeys, j0, encryptedJ0);
  Bytes expectedTag(16);
  for (int i = 0; i < 16; ++i)
    expectedTag[i] = static_cast<std::uint8_t>(expectedTagBytes[i] ^ encryptedJ0[i]);

  if (!constantTimeEqual(ByteView(expectedTag), tag)) return false;
  cryptCtr(roundKeys, j0, ciphertext, plaintextOut);
  return true;
}

}  // namespace bpsec

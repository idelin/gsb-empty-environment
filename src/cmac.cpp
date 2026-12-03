#include "nas5g/cmac.hpp"

#include "nas5g/aes.hpp"

#include <cstring>

namespace nas5g {

namespace {

void leftShiftOneBit(const uint8_t input[16], uint8_t output[16]) {
  uint8_t carry = 0;
  for (int index = 15; index >= 0; --index) {
    uint8_t nextCarry = static_cast<uint8_t>(input[index] >> 7);
    output[index] = static_cast<uint8_t>((input[index] << 1) | carry);
    carry = nextCarry;
  }
}

void generateSubkeys(const Aes128& cipher, uint8_t k1[16], uint8_t k2[16]) {
  uint8_t zeroBlock[16] = {};
  uint8_t lValue[16];
  cipher.encryptBlock(zeroBlock, lValue);

  leftShiftOneBit(lValue, k1);
  if ((lValue[0] & 0x80u) != 0) {
    k1[15] ^= 0x87u;  // Rb for AES (field polynomial 128 + 7 + 2 + 1)
  }

  leftShiftOneBit(k1, k2);
  if ((k1[0] & 0x80u) != 0) {
    k2[15] ^= 0x87u;
  }
}

}  // namespace

void aesCmacCompute(const uint8_t key[16], const uint8_t* message,
                    size_t messageLength, uint8_t mac[16]) {
  const Aes128 cipher(key);
  uint8_t k1[16];
  uint8_t k2[16];
  generateSubkeys(cipher, k1, k2);

  uint8_t chain[16] = {};
  size_t offset = 0;

  if (messageLength == 0) {
    uint8_t lastBlock[16] = {};
    lastBlock[0] = 0x80u;
    for (int i = 0; i < 16; ++i) {
      lastBlock[i] ^= k2[i];
    }
    cipher.encryptBlock(lastBlock, mac);
    return;
  }

  // Process every complete block except the final one.
  while (messageLength - offset > 16) {
    uint8_t block[16];
    std::memcpy(block, message + offset, 16);
    for (int i = 0; i < 16; ++i) {
      block[i] ^= chain[i];
    }
    cipher.encryptBlock(block, chain);
    offset += 16;
  }

  size_t remaining = messageLength - offset;
  uint8_t lastBlock[16] = {};
  std::memcpy(lastBlock, message + offset, remaining);

  if (remaining == 16) {
    for (int i = 0; i < 16; ++i) {
      lastBlock[i] ^= k1[i];
    }
  } else {
    lastBlock[remaining] = 0x80u;  // padding bit followed by zero bits
    for (int i = 0; i < 16; ++i) {
      lastBlock[i] ^= k2[i];
    }
  }

  for (int i = 0; i < 16; ++i) {
    lastBlock[i] ^= chain[i];
  }
  cipher.encryptBlock(lastBlock, mac);
}

void aesCmacCompute(const Key128& key, const ByteVector& message,
                    uint8_t mac[16]) {
  aesCmacCompute(key.data(), message.data(), message.size(), mac);
}

}  // namespace nas5g

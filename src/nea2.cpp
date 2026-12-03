#include "nas5g/nea2.hpp"

#include "nas5g/aes.hpp"
#include "nas5g/bytes.hpp"

namespace nas5g {

void applyNasNea2(const Key128& kNasEnc, uint32_t count,
                  Direction direction, uint8_t* data, size_t length) {
  const Aes128 cipher(kNasEnc);
  uint8_t counter[16] = {};
  writeBe32(counter, count);
  counter[4] = static_cast<uint8_t>(directionBit(direction) << 2);

  size_t offset = 0;
  while (offset < length) {
    uint8_t keystreamBlock[16];
    cipher.encryptBlock(counter, keystreamBlock);

    size_t blockLength = length - offset;
    if (blockLength > 16) {
      blockLength = 16;
    }
    for (size_t i = 0; i < blockLength; ++i) {
      data[offset + i] ^= keystreamBlock[i];
    }
    offset += blockLength;

    for (int byte = 15; byte >= 0; --byte) {
      ++counter[byte];
      if (counter[byte] != 0) {
        break;
      }
    }
  }
}

ByteVector encryptNasNea2(const Key128& kNasEnc, uint32_t count,
                          Direction direction, ByteSpan plaintext) {
  ByteVector output(plaintext.data(), plaintext.data() + plaintext.size());
  applyNasNea2(kNasEnc, count, direction, output.data(), output.size());
  return output;
}

ByteVector decryptNasNea2(const Key128& kNasEnc, uint32_t count,
                          Direction direction, ByteSpan ciphertext) {
  return encryptNasNea2(kNasEnc, count, direction, ciphertext);
}

}  // namespace nas5g

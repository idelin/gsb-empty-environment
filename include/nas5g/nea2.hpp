#pragma once

#include "nas5g/types.hpp"

#include <cstddef>
#include <cstdint>

namespace nas5g {

// 128-NEA2 (AES-CTR) NAS ciphering per TS 35.215. The 16-byte counter block
// is COUNT(32, big-endian) || BEARER(5) || DIRECTION(1) || 2 zero padding
// bits || 24 zero bits; the counter is incremented as a 128-bit big-endian
// integer. The operation is symmetric, so the same function encrypts and
// decrypts the inner NAS message in place.
void applyNasNea2(const Key128& kNasEnc, uint32_t count, Direction direction,
                  uint8_t* data, size_t length);

ByteVector encryptNasNea2(const Key128& kNasEnc, uint32_t count,
                         Direction direction, ByteSpan plaintext);

ByteVector decryptNasNea2(const Key128& kNasEnc, uint32_t count,
                         Direction direction, ByteSpan ciphertext);

}  // namespace nas5g

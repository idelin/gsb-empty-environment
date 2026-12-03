#pragma once

#include "nas5g/types.hpp"

#include <cstddef>
#include <cstdint>

namespace nas5g {

inline constexpr size_t kNasMacLength = 4;  // NAS MAC-I is 32 bits
inline constexpr uint8_t kNasBearerIdentity = 0;  // NAS uses bearer 0

// Computes the 4-octet NAS message authentication code using the 3GPP
// 128-NIA2 construction (AES-CMAC per TS 35.215):
//   CMAC input = COUNT-I(32) || BEARER(5) || DIRECTION(1) || MESSAGE
// packed MSB-first into octets (the two padding bits are zero), followed by
// the NAS PDU bytes whose MAC field is zero during calculation.
void computeNasEia2Mac4(const Key128& kNasInt, uint32_t count,
                        Direction direction, const uint8_t* message,
                        size_t messageLength, uint8_t macOut[4]);

bool verifyNasEia2Mac4(const Key128& kNasInt, uint32_t count,
                       Direction direction, const uint8_t* message,
                       size_t messageLength, const uint8_t receivedMac[4]);

}  // namespace nas5g

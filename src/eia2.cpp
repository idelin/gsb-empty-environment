#include "nas5g/eia2.hpp"

#include "nas5g/bytes.hpp"
#include "nas5g/cmac.hpp"

#include <vector>

namespace nas5g {

void computeNasEia2Mac4(const Key128& kNasInt, uint32_t count,
                        Direction direction, const uint8_t* message,
                        size_t messageLength, uint8_t macOut[4]) {
  uint8_t parameterPrefix[5];
  writeBe32(parameterPrefix, count);
  parameterPrefix[4] = static_cast<uint8_t>(
      (static_cast<uint8_t>(kNasBearerIdentity) << 3) |
      (directionBit(direction) << 2));

  ByteVector cmacInput;
  cmacInput.reserve(sizeof(parameterPrefix) + messageLength);
  cmacInput.insert(cmacInput.end(), parameterPrefix, parameterPrefix + 5);
  cmacInput.insert(cmacInput.end(), message, message + messageLength);

  uint8_t fullTag[16];
  aesCmacCompute(kNasInt.data(), cmacInput.data(), cmacInput.size(), fullTag);
  for (size_t i = 0; i < kNasMacLength; ++i) {
    macOut[i] = fullTag[i];
  }
}

bool verifyNasEia2Mac4(const Key128& kNasInt, uint32_t count,
                       Direction direction, const uint8_t* message,
                       size_t messageLength, const uint8_t receivedMac[4]) {
  uint8_t expectedMac[kNasMacLength];
  computeNasEia2Mac4(kNasInt, count, direction, message, messageLength,
                     expectedMac);
  return constantTimeEqual(expectedMac, receivedMac, kNasMacLength);
}

}  // namespace nas5g

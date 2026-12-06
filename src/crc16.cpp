#include "gsb/yubi_otp/crc16.hpp"

namespace gsb::yubi {

uint16_t crc16_iso13239(const uint8_t* data, std::size_t length,
                       uint16_t initial) noexcept {
  uint16_t crc = initial;
  for (std::size_t i = 0; i < length; ++i) {
    crc ^= static_cast<uint16_t>(data[i]);
    for (unsigned bit = 0; bit < 8; ++bit) {
      if ((crc & 0x0001u) != 0) {
        crc = static_cast<uint16_t>((crc >> 1) ^ 0x8408u);
      } else {
        crc = static_cast<uint16_t>(crc >> 1);
      }
    }
  }
  return crc;
}

bool yubi_crc_residual_valid(const PlaintextBlock& plaintext) noexcept {
  return crc16_iso13239(plaintext.data(), plaintext.size()) == kIso13239CrcResidual;
}

}  // namespace gsb::yubi

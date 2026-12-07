#include "tetra_aie/security_header.hpp"

namespace tetra {

std::array<std::uint8_t, kSecurityHeaderLen>
serializeHeaderPrefix(const SecurityHeader& header) {
  std::array<std::uint8_t, kSecurityHeaderLen> out{};
  out[0] = static_cast<std::uint8_t>(
      (kSecurityHeaderVersion << 4) |
      ((static_cast<std::uint8_t>(header.cls) & 0x03u) << 2) |
      (header.encrypted ? 0x02u : 0x00u) | (header.mac_present ? 0x01u : 0x00u));
  out[1] = static_cast<std::uint8_t>(header.key_type);
  out[2] = header.key_number;
  out[3] = 0;
  return out;
}

bool parseFrame(const std::vector<std::uint8_t>& frame, ParsedFrame& out) {
  if (frame.size() < kSecurityHeaderLen) {
    return false;
  }
  const std::uint8_t octet0 = frame[0];
  const std::uint8_t version = static_cast<std::uint8_t>(octet0 >> 4);
  if (version != kSecurityHeaderVersion) {
    return false;
  }
  SecurityHeader header;
  const std::uint8_t cls_bits = static_cast<std::uint8_t>((octet0 >> 2) & 0x03u);
  switch (cls_bits) {
  case 0:
    header.cls = SecurityClass::Clear;
    break;
  case 2:
    header.cls = SecurityClass::Class2;
    break;
  case 3:
    header.cls = SecurityClass::Class3;
    break;
  default:
    return false; // class value 0x1 is reserved
  }
  header.encrypted = (octet0 & 0x02u) != 0;
  header.mac_present = (octet0 & 0x01u) != 0;

  switch (frame[1]) {
  case 0:
    header.key_type = KeyType::None;
    break;
  case 1:
    header.key_type = KeyType::SCK;
    break;
  case 2:
    header.key_type = KeyType::DCK;
    break;
  case 3:
    header.key_type = KeyType::GCK;
    break;
  default:
    return false; // CCK never appears on the air; values > 3 reserved
  }
  header.key_number = frame[2];
  if (frame[3] != 0) {
    return false; // reserved octet must be zero
  }

  std::size_t offset = kSecurityHeaderLen;
  if (header.mac_present) {
    if (frame.size() < offset + kSecurityMacLen) {
      return false;
    }
    for (std::size_t i = 0; i < kSecurityMacLen; ++i) {
      header.mac[i] = frame[offset + i];
    }
    offset += kSecurityMacLen;
  }

  // Consistency: cleartext frames carry neither encryption nor MAC;
  // encrypted frames must be integrity protected.
  if (header.cls == SecurityClass::Clear) {
    if (header.encrypted || header.mac_present ||
        header.key_type != KeyType::None) {
      return false;
    }
  } else if (!header.encrypted || !header.mac_present) {
    return false;
  }

  out.header = header;
  for (std::size_t i = 0; i < kSecurityHeaderLen; ++i) {
    out.header_bytes[i] = frame[i];
  }
  out.payload.assign(frame.begin() + static_cast<std::ptrdiff_t>(offset),
                     frame.end());
  return true;
}

} // namespace tetra

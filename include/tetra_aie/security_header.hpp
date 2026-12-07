#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "tetra_aie/types.hpp"

namespace tetra {

// Big-endian link security header, fixed 4-octet prefix followed by an
// optional 16-octet truncated HMAC-SHA-256:
//
//   octet 0: version (bits 7..4, must be 1) | security class (bits 3..2) |
//            flags (bit 1: encrypted, bit 0: MAC present)
//   octet 1: key type (0 none, 1 SCK, 2 DCK, 3 GCK)
//   octet 2: key number (SCKN / GCKN, 0 for DCK)
//   octet 3: reserved (must be 0)
//   octets 4..19: MAC (only when the MAC-present flag is set)
//
// The MAC covers the 4-octet header prefix and the ciphertext.

constexpr std::size_t kSecurityHeaderLen = 4;
constexpr std::size_t kSecurityMacLen = 16;
constexpr std::uint8_t kSecurityHeaderVersion = 1;

struct SecurityHeader {
  SecurityClass cls = SecurityClass::Clear;
  KeyType key_type = KeyType::None;
  std::uint8_t key_number = 0;
  bool encrypted = false;
  bool mac_present = false;
  std::array<std::uint8_t, kSecurityMacLen> mac{};
};

struct ParsedFrame {
  SecurityHeader header;
  std::array<std::uint8_t, kSecurityHeaderLen> header_bytes{};
  std::vector<std::uint8_t> payload; // ciphertext (or cleartext)
};

std::array<std::uint8_t, kSecurityHeaderLen>
serializeHeaderPrefix(const SecurityHeader& header);

// Parses a received frame. Returns false when the frame is malformed
// (too short, bad version, inconsistent flags, reserved bits set).
bool parseFrame(const std::vector<std::uint8_t>& frame, ParsedFrame& out);

} // namespace tetra

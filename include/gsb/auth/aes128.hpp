#pragma once

#include <array>
#include <cstdint>

#include "gsb/auth/bytes.hpp"

namespace gsb::auth {

// AES-128 block cipher (FIPS 197), encryption direction only. GCM only needs
// the AES forward primitive (CTR keystream and GHASH subkey H).
class Aes128 {
public:
  // key must be exactly 16 bytes.
  explicit Aes128(ByteSpan key);

  void encryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const;
  std::array<std::uint8_t, 16> encryptBlock(const std::array<std::uint8_t, 16>& input) const;

private:
  std::array<std::uint32_t, 44> round_keys_{};
};

}  // namespace gsb::auth

#pragma once

#include "nas5g/types.hpp"

namespace nas5g {

// Minimal FIPS-197 AES-128 block cipher used by the 128-NIA2 (AES-CMAC)
// integrity algorithm and the 128-NEA2 (AES-CTR) ciphering algorithm.
// No external cryptographic dependency is required.
class Aes128 {
public:
  explicit Aes128(const uint8_t key[16]);
  explicit Aes128(const Key128& key) : Aes128(key.data()) {}

  // Encrypts exactly one 16-byte block. Input and output may alias.
  void encryptBlock(const uint8_t input[16], uint8_t output[16]) const;

private:
  uint8_t round_key_[176];
};

}  // namespace nas5g

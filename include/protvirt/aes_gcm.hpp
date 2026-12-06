#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "protvirt/byte_io.hpp"

namespace protvirt {

inline constexpr std::size_t AES256_KEY_SIZE = 32;
inline constexpr std::size_t AES_BLOCK_SIZE = 16;
inline constexpr std::size_t GCM_TAG_SIZE = 16;
inline constexpr std::size_t GCM_IV_SIZE = 12;

using Aes256KeyBytes = std::array<uint8_t, AES256_KEY_SIZE>;
using GcmTagBytes = std::array<uint8_t, GCM_TAG_SIZE>;

// AES-256 block encryption (FIPS-197). Only the forward cipher is needed:
// GCM builds its confidentiality stream and GHASH subkey from AES encrypt.
class Aes256 {
public:
    explicit Aes256(const Aes256KeyBytes& key);

    void encrypt_block(const uint8_t input[AES_BLOCK_SIZE],
                       uint8_t output[AES_BLOCK_SIZE]) const;

private:
    std::array<uint32_t, 60> round_keys_{};  // 14 rounds * 4 words + ... = 60
};

struct GcmSealed {
    ByteBuffer ciphertext;
    GcmTagBytes tag{};
};

// AES-256-GCM with the standard 96-bit (12-byte) nonce. Pure standard C++17.
class Aes256Gcm {
public:
    explicit Aes256Gcm(const Aes256KeyBytes& key);

    // Encrypts `plaintext` and produces a 16-byte authentication tag over
    // AAD + ciphertext. Requires iv.size() == GCM_IV_SIZE; returns false
    // (with `out` left unchanged) otherwise.
    bool seal(ByteSpan iv, ByteSpan aad, ByteSpan plaintext,
              GcmSealed& out) const;

    // Verifies the tag in constant time and decrypts. Returns false (without
    // producing plaintext) on bad IV length or authentication failure.
    bool open(ByteSpan iv, ByteSpan aad, ByteSpan ciphertext,
              const GcmTagBytes& tag, ByteBuffer& plaintext) const;

    const Aes256& aes() const { return aes_; }

private:
    Aes256 aes_;
    std::array<uint8_t, AES_BLOCK_SIZE> h_{};  // GHASH subkey E(K, 0^128)
};

}  // namespace protvirt

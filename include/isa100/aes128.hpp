#pragma once

#include "isa100/types.hpp"

#include <array>

namespace isa100 {

// AES-128 (FIPS-197) block encryption. CCM* only requires the forward
// cipher: CBC-MAC, CTR keystream and tag masking all invoke AES encrypt.
class Aes128 {
public:
    Aes128() = default;
    explicit Aes128(const std::array<Byte, kAes128KeyBytes>& key) { set_key(key.data()); }

    void set_key(const Byte key[kAes128KeyBytes]);

    // Encrypt one 16-byte block. Input and output may alias.
    void encrypt_block(const Byte input[kAesBlockBytes], Byte output[kAesBlockBytes]) const;

    std::array<Byte, kAesBlockBytes> encrypt_block(
        const std::array<Byte, kAesBlockBytes>& input) const;

private:
    std::array<Byte, 176> round_keys_{}; // 11 round keys * 16 bytes
};

std::array<Byte, kAesBlockBytes> aes128_encrypt_block(
    const std::array<Byte, kAes128KeyBytes>& key,
    const std::array<Byte, kAesBlockBytes>& block);

} // namespace isa100

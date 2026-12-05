#pragma once

#include "mioty/common.hpp"

#include <array>

namespace mioty {

// AES-128 block cipher (FIPS-197). The component only needs the ECB block
// primitive for CMAC and CTR; full decrypt is provided for verification and
// ECB decryption use cases.
class Aes128 {
public:
    Aes128() = default;
    explicit Aes128(const Bytes& key);
    explicit Aes128(const std::array<std::uint8_t, AES_KEY_SIZE>& key);

    Error setKey(const Bytes& key);
    Error setKey(const std::array<std::uint8_t, AES_KEY_SIZE>& key);

    bool valid() const { return keyLoaded_; }

    void encryptBlock(const std::uint8_t* input, std::uint8_t* output) const;
    void decryptBlock(const std::uint8_t* input, std::uint8_t* output) const;

    std::array<std::uint8_t, AES_BLOCK_SIZE>
    encryptBlock(const std::array<std::uint8_t, AES_BLOCK_SIZE>& block) const;
    std::array<std::uint8_t, AES_BLOCK_SIZE>
    decryptBlock(const std::array<std::uint8_t, AES_BLOCK_SIZE>& block) const;

private:
    std::array<std::array<std::uint8_t, AES_BLOCK_SIZE>, 11> roundKeys_{};
    bool keyLoaded_ = false;
};

} // namespace mioty

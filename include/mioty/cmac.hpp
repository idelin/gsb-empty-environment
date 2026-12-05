#pragma once

#include "mioty/common.hpp"

#include <array>

namespace mioty {

// Full AES-128-CMAC per RFC 4493 (16-byte tag).
std::array<std::uint8_t, CMAC_FULL_SIZE>
aes128Cmac(const std::array<std::uint8_t, AES_KEY_SIZE>& key,
            const std::uint8_t* message, std::size_t length);

Bytes aes128CmacBytes(const Bytes& key, const Bytes& message);

// 32-bit truncated tag: the four most significant bytes of CMAC.
Tag32 aes128CmacTag32(const std::array<std::uint8_t, AES_KEY_SIZE>& key,
                      const std::uint8_t* message, std::size_t length);

Tag32 aes128CmacTag32(const Bytes& key, const Bytes& message);

Tag32 truncateCmac32(const std::array<std::uint8_t, CMAC_FULL_SIZE>& fullTag);

bool tag32Equal(const Tag32& expected, const Tag32& actual);

} // namespace mioty

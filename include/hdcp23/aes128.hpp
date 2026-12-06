#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "hdcp23/bytes.hpp"

namespace hdcp23 {

using Aes128Key = std::array<std::uint8_t, 16>;
using AesBlock = std::array<std::uint8_t, 16>;

class Aes128 {
public:
    explicit Aes128(const Aes128Key& key);

    AesBlock encrypt_block(const AesBlock& block) const;

private:
    std::array<std::uint8_t, 176> round_keys_{};
};

// Standard AES-128-CTR. The counter block is interpreted as a 128-bit
// big-endian integer and incremented after every 16-byte keystream block.
ByteVector aes128_ctr(const Aes128Key& key, AesBlock counter,
                      const std::uint8_t* data, std::size_t size);

ByteVector aes128_ctr(const Aes128Key& key, const AesBlock& counter,
                      const ByteVector& data);

}  // namespace hdcp23

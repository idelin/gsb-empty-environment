#pragma once

#include "cbke/common.hpp"

namespace cbke {

/// FIPS 180-4 SHA-256, streaming implementation with no external dependency.
class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    void update(const Bytes& data);

    /// Writes the 32-byte digest and resets the context.
    void final(std::uint8_t out[32]);
    Bytes digest();

    static Bytes hash(const std::uint8_t* data, std::size_t length);
    static Bytes hash(const Bytes& data);

private:
    void compress(const std::uint8_t block[64]);

    std::uint32_t state_[8];
    std::uint64_t bit_length_;
    std::uint8_t buffer_[64];
    std::size_t buffer_length_;
};

Bytes sha256(const std::uint8_t* data, std::size_t length);
Bytes sha256(const Bytes& data);

} // namespace cbke

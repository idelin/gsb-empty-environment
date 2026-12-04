#pragma once

#include "ldacs/common.hpp"

namespace ldacs {

// Streaming SHA-256 (FIPS 180-4), implemented from the standard.
class Sha256 {
public:
    Sha256();

    void update(const uint8_t* data, size_t length);
    void finish(uint8_t output[32]);

    static std::array<uint8_t, 32> hash32(const uint8_t* data, size_t length);
    static Bytes hashBytes(const uint8_t* data, size_t length);
    static std::array<uint8_t, 32> hash32(const Bytes& data);
    static Bytes hashBytes(const Bytes& data);

private:
    void compress(const uint8_t block[64]);

    uint32_t state_[8];
    uint64_t bitLength_ = 0;
    uint8_t buffer_[64] = {};
    size_t bufferLength_ = 0;
};

std::array<uint8_t, 32> sha256(const uint8_t* data, size_t length);
Bytes sha256Bytes(const Bytes& data);

} // namespace ldacs

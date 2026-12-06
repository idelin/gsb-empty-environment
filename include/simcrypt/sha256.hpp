#pragma once

#include <cstddef>
#include <cstdint>

#include "simcrypt/byte_io.hpp"

namespace simcrypt::sha256 {

constexpr std::size_t DIGEST_SIZE = 32;
constexpr std::size_t BLOCK_SIZE = 64;

// Streaming SHA-256 (FIPS 180-4), implemented with the C++17 standard
// library only.
class Hasher {
public:
    Hasher();

    void reset();
    void update(const std::uint8_t* data, std::size_t length);
    void update(const Bytes& data) { update(data.data(), data.size()); }
    void finalize(std::uint8_t out[DIGEST_SIZE]);
    Bytes digest();

private:
    void compressBlock(const std::uint8_t block[BLOCK_SIZE]);

    std::uint32_t state_[8];
    std::uint64_t bit_length_ = 0;
    std::uint8_t buffer_[BLOCK_SIZE];
    std::size_t buffer_length_ = 0;
};

Bytes hash(const std::uint8_t* data, std::size_t length);
Bytes hash(const Bytes& data);
void hashInto(const std::uint8_t* data, std::size_t length,
              std::uint8_t out[DIGEST_SIZE]);

}  // namespace simcrypt::sha256

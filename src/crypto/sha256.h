#pragma once

#include <cstddef>
#include <cstdint>

namespace sscp {

// Streaming SHA-256 (FIPS 180-4), self contained.
class Sha256 {
public:
    Sha256();
    void update(const std::uint8_t* data, std::size_t n);
    void finish(std::uint8_t out[32]);

    static void hash(const std::uint8_t* data, std::size_t n,
                     std::uint8_t out[32]);

private:
    void compress(const std::uint8_t block[64]);
    std::uint32_t state_[8];
    std::uint64_t bitlen_;
    std::uint8_t buffer_[64];
    std::size_t buflen_;
};

} // namespace sscp

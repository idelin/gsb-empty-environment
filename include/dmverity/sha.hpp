// SPDX-License-Identifier: MIT
//
// sha.hpp - Self-contained FIPS 180-4 SHA-256 and SHA-512 implementations.
// No third-party dependencies; pure portable C++17.

#ifndef DMVERITY_SHA_HPP
#define DMVERITY_SHA_HPP

#include <cstddef>
#include <cstdint>

namespace dmverity {

class Sha256 {
public:
    static constexpr std::size_t kDigestSize = 32;
    static constexpr std::size_t kBlockSize = 64;

    Sha256();
    void update(const std::uint8_t* data, std::size_t length);
    void finish(std::uint8_t digest[kDigestSize]);
    static void hash(const std::uint8_t* data, std::size_t length,
                     std::uint8_t digest[kDigestSize]);

private:
    void compress(const std::uint8_t block[kBlockSize]);

    std::uint32_t state_[8];
    std::uint64_t bit_length_ = 0;
    std::uint8_t buffer_[kBlockSize];
    std::size_t buffer_length_ = 0;
    bool finished_ = false;
};

class Sha512 {
public:
    static constexpr std::size_t kDigestSize = 64;
    static constexpr std::size_t kBlockSize = 128;

    Sha512();
    void update(const std::uint8_t* data, std::size_t length);
    void finish(std::uint8_t digest[kDigestSize]);
    static void hash(const std::uint8_t* data, std::size_t length,
                     std::uint8_t digest[kDigestSize]);

private:
    void compress(const std::uint8_t block[kBlockSize]);

    std::uint64_t state_[8];
    std::uint64_t bit_length_high_ = 0;
    std::uint64_t bit_length_low_ = 0;
    std::uint8_t buffer_[kBlockSize];
    std::size_t buffer_length_ = 0;
    bool finished_ = false;
};

}  // namespace dmverity

#endif  // DMVERITY_SHA_HPP

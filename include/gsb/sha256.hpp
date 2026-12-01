#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gsb {

using Sha256Digest = std::array<std::uint8_t, 32>;

/// Minimal streaming FIPS 180-4 SHA-256 implementation with no external dependency.
class Sha256 {
public:
    Sha256() noexcept;

    void update(const std::uint8_t* data, std::size_t size) noexcept;
    Sha256Digest final_digest() noexcept;

    static Sha256Digest hash(const std::uint8_t* data, std::size_t size) noexcept;
    static Sha256Digest hash(const std::vector<std::uint8_t>& data) noexcept;

private:
    void compress(const std::uint8_t block[64]) noexcept;

    std::uint32_t state_[8];
    std::uint8_t buffer_[64];
    std::size_t buffer_length_;
    std::uint64_t total_bytes_;
    bool finalized_;
};

/// Constant-time digest comparison. Both inputs must have SHA-256 length.
bool constant_time_equal(const Sha256Digest& expected, const Sha256Digest& actual) noexcept;

}  // namespace gsb

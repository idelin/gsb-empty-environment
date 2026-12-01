#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace peauth {

// Pure C++17 SHA-256 (FIPS 180-4) implementation with no external dependency.
// All methods are safe to call with attacker-controlled byte ranges; the class
// performs no allocation while streaming.
class Sha256 {
public:
    using Digest = std::array<std::uint8_t, 32>;

    Sha256() noexcept;

    void reset() noexcept;

    void update(const std::uint8_t* data, std::size_t length) noexcept;
    void update(const std::vector<std::uint8_t>& data) noexcept;

    // Pads the message, writes the 32-byte big-endian digest and resets the
    // hasher so the instance can be reused.
    Digest finalize() noexcept;

    static Digest hash(const std::uint8_t* data, std::size_t length) noexcept;
    static Digest hash(const std::vector<std::uint8_t>& data) noexcept;

private:
    void compressBlock(const std::uint8_t* block) noexcept;

    std::uint32_t state_[8];
    std::uint64_t bit_length_;
    std::uint8_t buffer_[64];
    std::size_t buffer_length_;
};

// Constant-time byte comparison. Returns true iff the two buffers of `length`
// bytes are equal. The comparison work is data-independent in length.
bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) noexcept;

// Lowercase hex encoding of a 32-byte digest (64 characters).
std::string digestToHex(const Sha256::Digest& digest);

}  // namespace peauth

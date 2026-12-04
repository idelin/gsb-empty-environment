#pragma once

#include "rot_verify/span.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace rot_verify {

inline constexpr std::size_t kSha384DigestSize = 48;
using Digest48 = std::array<uint8_t, kSha384DigestSize>;

// Streaming FIPS 180-4 SHA-384 (SHA-512 compression, 384-bit truncation).
// Pure C++17, no external dependency.
class Sha384 {
public:
    Sha384();

    void update(ByteSpan data);
    void update(const uint8_t* data, std::size_t length);
    Digest48 finalize();

    static Digest48 hash(ByteSpan data);

private:
    void compress_block(const uint8_t block[128]);

    uint64_t state_[8];
    uint8_t buffer_[128];
    std::size_t buffer_length_ = 0;
    uint64_t total_length_ = 0;
    bool finalized_ = false;
};

Digest48 sha384_hash(ByteSpan data);
Digest48 sha384_hash(const uint8_t* data, std::size_t length);

// Constant-time comparison of two 48-byte digests/CDIs.
bool constant_time_equal(const Digest48& left, const Digest48& right) noexcept;

// Lowercase hex encoding for diagnostics and test output.
std::string to_hex(const Digest48& digest);

}  // namespace rot_verify

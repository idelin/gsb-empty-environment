// SPDX-License-Identifier: MIT
// Minimal, zero-dependency SHA-256 and HMAC-SHA256 for the LMP
// integrity-authentication object (Class 250).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lmp {

constexpr std::size_t kSha256DigestSize = 32;
constexpr std::size_t kSha256BlockSize = 64;

using Sha256Digest = std::array<uint8_t, kSha256DigestSize>;

// Streaming SHA-256. All methods are exception-safe apart from bad_alloc
// from the caller's containers; the core itself uses no heap.
class Sha256 {
public:
    Sha256();

    void update(const uint8_t* data, std::size_t len);
    void update(const std::vector<uint8_t>& data);

    Sha256Digest finalize();

    static Sha256Digest hash(const uint8_t* data, std::size_t len);
    static Sha256Digest hash(const std::vector<uint8_t>& data);

private:
    void compress(const uint8_t* block);

    uint32_t state_[8];
    uint64_t bit_length_;
    uint8_t buffer_[kSha256BlockSize];
    std::size_t buffer_len_;
    bool finalized_;
};

// HMAC-SHA256 (RFC 2104). `key` may be any length; keys longer than the
// hash block size are hashed first, exactly as required.
Sha256Digest hmacSha256(const uint8_t* key, std::size_t key_len,
                       const uint8_t* message, std::size_t message_len);

Sha256Digest hmacSha256(const std::vector<uint8_t>& key,
                        const std::vector<uint8_t>& message);

// Constant-time comparison of two fixed-size digests.
bool constantTimeEqual(const uint8_t* lhs, const uint8_t* rhs, std::size_t len);

// Hex encoding helper (lowercase), mainly for diagnostics/tests.
std::string toHex(const uint8_t* data, std::size_t len);
std::string toHex(const Sha256Digest& digest);

} // namespace lmp

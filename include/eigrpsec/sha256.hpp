// eigrpsec/sha256.hpp - Self-contained SHA-256 (FIPS 180-4) and HMAC-SHA-256 (RFC 2104).
// C++17 standard library only, no third-party dependencies.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace eigrpsec {

using Sha256Digest = std::array<uint8_t, 32>;

class Sha256 {
public:
    Sha256();

    void update(const uint8_t* data, std::size_t length);
    void update(const std::vector<uint8_t>& data);
    void update(const std::string& data);

    Sha256Digest finalize();

    static Sha256Digest hash(const uint8_t* data, std::size_t length);
    static Sha256Digest hash(const std::vector<uint8_t>& data);
    static Sha256Digest hash(const std::string& data);

private:
    void compressBlock(const uint8_t block[64]);

    uint32_t state_[8];
    uint64_t bitLength_ = 0;
    uint8_t buffer_[64];
    std::size_t bufferLength_ = 0;
};

// HMAC-SHA-256 over a message with an arbitrary-length key.
Sha256Digest hmacSha256(const uint8_t* key, std::size_t keyLength,
                         const uint8_t* message, std::size_t messageLength);
Sha256Digest hmacSha256(const std::vector<uint8_t>& key,
                         const std::vector<uint8_t>& message);
Sha256Digest hmacSha256(const std::string& key,
                       const std::vector<uint8_t>& message);

// Data-independent constant-time comparison (no early exit on mismatch).
bool constantTimeEqual(const uint8_t* left, const uint8_t* right, std::size_t length);
bool constantTimeEqual(const Sha256Digest& left, const Sha256Digest& right);

std::string toHex(const uint8_t* data, std::size_t length);
std::string toHex(const Sha256Digest& digest);
std::string toHex(const std::vector<uint8_t>& data);

// Parses a lowercase/uppercase hex string into bytes. Throws std::invalid_argument
// when the input is not an even-length hex string.
std::vector<uint8_t> fromHex(const std::string& hex);

} // namespace eigrpsec

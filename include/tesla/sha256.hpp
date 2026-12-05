#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tesla {

constexpr size_t SHA256_DIGEST_SIZE = 32;
constexpr size_t SHA256_BLOCK_SIZE = 64;

using Sha256Digest = std::array<uint8_t, SHA256_DIGEST_SIZE>;
using ByteVector = std::vector<uint8_t>;

// Streaming SHA-256 (FIPS 180-4), zero third-party dependencies.
class Sha256 {
public:
    Sha256() noexcept;

    void reset() noexcept;
    void update(const uint8_t* data, size_t len) noexcept;
    void update(const ByteVector& data) { update(data.data(), data.size()); }
    void update(const std::string& data) {
        update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    }

    Sha256Digest finalize() noexcept;

    static Sha256Digest hash(const uint8_t* data, size_t len) noexcept;
    static Sha256Digest hash(const ByteVector& data) noexcept {
        return hash(data.data(), data.size());
    }
    static Sha256Digest hash(const std::string& data) noexcept {
        return hash(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    }

private:
    void compress(const uint8_t* block) noexcept;

    uint32_t state_[8];
    uint64_t bit_length_;
    uint8_t buffer_[SHA256_BLOCK_SIZE];
    size_t buffer_length_;
};

Sha256Digest sha256(const uint8_t* data, size_t len) noexcept;
Sha256Digest sha256(const ByteVector& data) noexcept;

// HMAC-SHA256 (RFC 2104), full 32-byte digest.
Sha256Digest hmacSha256(const uint8_t* key, size_t key_len,
                        const uint8_t* message, size_t message_len) noexcept;
Sha256Digest hmacSha256(const ByteVector& key, const ByteVector& message) noexcept;
Sha256Digest hmacSha256(const Sha256Digest& key,
                        const uint8_t* message, size_t message_len) noexcept;
Sha256Digest hmacSha256(const Sha256Digest& key,
                          const ByteVector& message) noexcept;

// Truncated HMAC-SHA256 tag (first mac_len bytes, 1 <= mac_len <= 32).
ByteVector truncatedHmacSha256(const Sha256Digest& key,
                               const uint8_t* message, size_t message_len,
                               size_t mac_len);
ByteVector truncatedHmacSha256(const Sha256Digest& key,
                               const ByteVector& message, size_t mac_len);

// Constant-time byte comparison. Returns true only when all n bytes match.
bool constantTimeEquals(const uint8_t* a, const uint8_t* b, size_t n) noexcept;
bool constantTimeEquals(const ByteVector& a, const ByteVector& b) noexcept;

// Hex helpers used by tests and diagnostics.
std::string hexEncode(const uint8_t* data, size_t len);
std::string hexEncode(const ByteVector& data);
std::string hexEncode(const Sha256Digest& digest);
ByteVector hexDecode(const std::string& hex);

// Convenience: convert a string to a byte vector.
ByteVector toBytes(const std::string& text);
std::string toString(const ByteVector& bytes);

} // namespace tesla

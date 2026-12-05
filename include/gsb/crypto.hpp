#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

// Pure standard-library SHA-256 (FIPS 180-4).
class Sha256 {
public:
    Sha256() = default;

    void update(const uint8_t* data, std::size_t length);
    void update(const std::vector<uint8_t>& data) {
        update(data.data(), data.size());
    }
    void update(const std::string& data) {
        update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    }

    // Pads and returns the digest. Calling twice is not supported.
    std::array<uint8_t, 32> finalize();

private:
    void transform(const uint8_t block[64]);

    uint32_t state_[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint8_t buffer_[64]{};
    std::size_t buffer_length_ = 0;
    uint64_t total_length_ = 0;
};

std::array<uint8_t, 32> sha256(const uint8_t* data, std::size_t length);
std::array<uint8_t, 32> sha256(const std::vector<uint8_t>& data);
std::array<uint8_t, 32> sha256(const std::string& data);

// HMAC-SHA256 (RFC 2104).
std::array<uint8_t, 32> hmacSha256(const uint8_t* key, std::size_t key_length,
                                   const uint8_t* message,
                                   std::size_t message_length);
std::array<uint8_t, 32> hmacSha256(const std::vector<uint8_t>& key,
                                  const std::vector<uint8_t>& message);

// Constant-time byte comparison (timing-safe enough for MAC verification).
bool constantTimeEquals(const uint8_t* left, const uint8_t* right,
                        std::size_t length);

// Hex encoding helpers for diagnostics/tests.
std::string toHex(const uint8_t* data, std::size_t length);
std::string toHex(const std::array<uint8_t, 32>& digest);

} // namespace gsb

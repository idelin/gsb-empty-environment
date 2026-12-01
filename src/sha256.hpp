#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ikev2guard::crypto {

void sha256(const std::uint8_t* data, std::size_t length,
            std::uint8_t digest[32]);

void hmacSha256(const std::uint8_t* key, std::size_t key_length,
                const std::uint8_t* message, std::size_t message_length,
                std::uint8_t mac[32]);

// Constant-time comparison of two fixed-length buffers.
bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b,
                       std::size_t length);

std::vector<std::uint8_t> hmacSha256Vector(const std::vector<std::uint8_t>& key,
                                          const std::vector<std::uint8_t>& message);

} // namespace ikev2guard::crypto

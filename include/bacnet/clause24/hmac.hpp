#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "bacnet/clause24/bytes.hpp"

namespace bacnet::clause24 {

// HMAC-SHA-256 (RFC 2104), full 32-byte tag.
std::array<Byte, 32> hmacSha256(const Byte* key, std::size_t keyLength,
                                const Byte* message, std::size_t messageLength);

std::array<Byte, 32> hmacSha256(const Bytes& key, const Bytes& message);
std::array<Byte, 32> hmacSha256(const std::array<Byte, 32>& key, ByteView message);

// BACnet Clause 24 signature: HMAC-SHA-256 truncated to its first 128 bits
// (16 octets), carried as the trailing Security Wrapper signature.
std::array<Byte, 16> hmacSha256Truncated128(const Byte* key, std::size_t keyLength,
                                             const Byte* message, std::size_t messageLength);

std::array<Byte, 16> hmacSha256Truncated128(const std::array<Byte, 32>& key,
                                            ByteView message);

} // namespace bacnet::clause24

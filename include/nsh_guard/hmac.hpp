#pragma once

#include "nsh_guard/common.hpp"

#include <cstddef>
#include <cstdint>

namespace nshguard {

enum class MacAlgorithm : std::uint8_t {
    HmacSha256_128 = 0x1,
    HmacSha256_256 = 0x2
};

Bytes hmacSha256(const Bytes& key, const std::uint8_t* message, std::size_t message_size);
Bytes hmacSha256(const Bytes& key, const Bytes& message);
Bytes hmacSha256Tag(const Bytes& key, const Bytes& message, MacAlgorithm algorithm);

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right, std::size_t size);
bool constantTimeEqual(const Bytes& left, const Bytes& right);

}  // namespace nshguard

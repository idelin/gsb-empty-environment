#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "shim6/bytes.hpp"
#include "shim6/sha256.hpp"

namespace shim6 {

Sha256Digest hmacSha256(const Bytes& key, const Bytes& message);
Sha256Digest hmacSha256(const std::uint8_t* key, std::size_t key_length,
                        const std::uint8_t* message, std::size_t message_length);

Bytes hmacSha256Bytes(const Bytes& key, const Bytes& message);

} // namespace shim6

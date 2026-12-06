#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "hdcp23/bytes.hpp"
#include "hdcp23/sha256.hpp"

namespace hdcp23 {

using HmacSha256Digest = Sha256Digest;

HmacSha256Digest hmac_sha256(const std::uint8_t* key, std::size_t key_length,
                             const std::uint8_t* message, std::size_t message_length);

HmacSha256Digest hmac_sha256(const ByteVector& key, const ByteVector& message);

template <std::size_t KeyLength, std::size_t MessageLength>
HmacSha256Digest hmac_sha256(const std::array<std::uint8_t, KeyLength>& key,
                             const std::array<std::uint8_t, MessageLength>& message) {
    return hmac_sha256(key.data(), key.size(), message.data(), message.size());
}

template <std::size_t KeyLength>
HmacSha256Digest hmac_sha256(const std::array<std::uint8_t, KeyLength>& key,
                             const ByteVector& message) {
    return hmac_sha256(key.data(), key.size(), message.data(), message.size());
}

}  // namespace hdcp23
